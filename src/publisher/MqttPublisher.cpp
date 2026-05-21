#include "mqtt/publisher/MqttPublisher.hpp"
#include "mqtt/logging/Logger.hpp"
#include "mqtt/monitoring/Metrics.hpp"

#include <mqtt/async_client.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>

namespace mqtt {

// ── Paho callback adapter ──────────────────────────────────────────────────────
class PahoPublishCallbacks
    : public ::mqtt::callback
    , public ::mqtt::iaction_listener
{
public:
    explicit PahoPublishCallbacks(MqttPublisher::Impl& owner) : owner_(owner) {}

    void connected(const std::string& cause) override;
    void connection_lost(const std::string& cause) override;
    void message_arrived(::mqtt::const_message_ptr) override {}
    void delivery_complete(::mqtt::delivery_token_ptr tok) override {
        if (tok) MQTT_LOG_TRACE("Delivery complete token={}", tok->get_message_id());
    }
    void on_success(const ::mqtt::token& tok) override;
    void on_failure(const ::mqtt::token& tok) override;

    PublishAckCallback ackCallback;

private:
    MqttPublisher::Impl& owner_;
};

// ── PIMPL struct ──────────────────────────────────────────────────────────────
struct MqttPublisher::Impl {
    ConnectionConfig config;
    TlsConfig        tlsConfig;

    std::unique_ptr<::mqtt::async_client>        client;
    std::unique_ptr<PahoPublishCallbacks>        callbacks;
    std::shared_ptr<Metrics>                     metrics;

    std::atomic<ConnectionState>                 state{ConnectionState::Disconnected};
    int                                          defaultQos{0};
    bool                                         defaultRetained{false};

    std::jthread                                 reconnectThread;
    std::mutex                                   reconnectMtx;
    std::condition_variable                      reconnectCv;
    bool                                         reconnectRequested{false};

    // ── Helpers ────────────────────────────────────────────────────────────────
    void transitionState(ConnectionState s) {
        const auto prev = state.exchange(s);
        if (prev != s)
            MQTT_LOG_DEBUG("Publisher: {} → {}", toString(prev), toString(s));
    }

    ::mqtt::connect_options buildConnectOptions() const {
        ::mqtt::connect_options_builder b;
        b.clean_session(config.cleanSession)
         .keep_alive_interval(std::chrono::seconds{config.keepaliveSeconds})
         .connect_timeout(config.connectTimeout)
         .automatic_reconnect(false);

        if (config.username) b.user_name(*config.username);
        if (config.password) b.password(*config.password);
        b.mqtt_version(config.mqttVersion == MqttVersion::V50
                       ? MQTTVERSION_5 : MQTTVERSION_3_1_1);

        if (config.will) {
            const auto& w = *config.will;
            b.will(::mqtt::message{w.topic, w.payload, w.qos, w.retained});
        }

        auto opts = b.finalize();
        if (tlsConfig.enabled) applyTls(opts);
        return opts;
    }

    void applyTls(::mqtt::connect_options& opts) const {
        ::mqtt::ssl_options ssl;
        ssl.set_ca_path(tlsConfig.caCertFile);
        if (tlsConfig.clientCertFile)    ssl.set_key_store(*tlsConfig.clientCertFile);
        if (tlsConfig.clientKeyFile)     ssl.set_private_key(*tlsConfig.clientKeyFile);
        if (tlsConfig.clientKeyPassword) ssl.set_private_key_password(*tlsConfig.clientKeyPassword);
        ssl.set_verify(tlsConfig.verifyPeer);
        opts.set_ssl(ssl);
    }

    void scheduleReconnect(MqttPublisher& owner);
};

// ── Callback implementations (need Impl defined first) ────────────────────────
void PahoPublishCallbacks::connected(const std::string& cause) {
    MQTT_LOG_INFO("Publisher connected: {}", cause);
    owner_.transitionState(ConnectionState::Connected);
    owner_.metrics->setConnected(true);
}

void PahoPublishCallbacks::connection_lost(const std::string& cause) {
    MQTT_LOG_WARN("Publisher connection lost: {}", cause);
    owner_.transitionState(ConnectionState::Reconnecting);
    owner_.metrics->setConnected(false);
    owner_.metrics->recordReconnect();
}

void PahoPublishCallbacks::on_success(const ::mqtt::token& tok) {
    if (ackCallback) ackCallback(tok.get_message_id(), ErrorCode::Ok);
}

void PahoPublishCallbacks::on_failure(const ::mqtt::token& tok) {
    MQTT_LOG_ERROR("Async publish failed token={} rc={}", tok.get_message_id(), tok.get_return_code());
    owner_.metrics->recordPublishFail();
    if (ackCallback) ackCallback(tok.get_message_id(), ErrorCode::PublishFailed);
}

// ── Constructor / Destructor ───────────────────────────────────────────────────
MqttPublisher::MqttPublisher(ConnectionConfig config, TlsConfig tlsConfig)
    : impl_(std::make_unique<Impl>())
{
    impl_->config    = std::move(config);
    impl_->tlsConfig = std::move(tlsConfig);
    impl_->metrics   = std::make_shared<Metrics>();

    if (impl_->config.brokerUrls.empty())
        throw std::invalid_argument("MqttPublisher: brokerUrls must not be empty");

    if (impl_->config.clientId.empty()) {
        impl_->config.clientId = "mqtt-pub-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
    }

    impl_->client = std::make_unique<::mqtt::async_client>(
        impl_->config.brokerUrls[0], impl_->config.clientId,
        static_cast<int>(impl_->config.offlineBufferSize));

    impl_->callbacks = std::make_unique<PahoPublishCallbacks>(*impl_);
    impl_->client->set_callback(*impl_->callbacks);

    MQTT_LOG_INFO("MqttPublisher created broker={} clientId={}",
                  impl_->config.brokerUrls[0], impl_->config.clientId);
}

MqttPublisher::~MqttPublisher() {
    if (isConnected()) {
        try { disconnect(std::chrono::milliseconds{1000}); } catch (...) {}
    }
    if (impl_->reconnectThread.joinable()) {
        impl_->reconnectThread.request_stop();
        impl_->reconnectCv.notify_all();
    }
}

// ── Public API ─────────────────────────────────────────────────────────────────
Result<void> MqttPublisher::connect() {
    if (impl_->state == ConnectionState::Connected)
        return Result<void>::err(ConnectionException{ErrorCode::AlreadyConnected, "Already connected"});

    impl_->transitionState(ConnectionState::Connecting);
    try {
        auto tok = impl_->client->connect(impl_->buildConnectOptions());
        tok->wait_for(impl_->config.connectTimeout);
        if (!tok->is_complete()) {
            impl_->transitionState(ConnectionState::Failed);
            return Result<void>::err(ConnectionException{ErrorCode::ConnectionTimeout, "Connect timed out"});
        }
        return Result<void>::ok();
    } catch (const ::mqtt::exception& e) {
        impl_->transitionState(ConnectionState::Failed);
        return Result<void>::err(ConnectionException{ErrorCode::ConnectionFailed,
            std::string("Connect failed: ") + e.what()});
    }
}

Result<void> MqttPublisher::disconnect(std::chrono::milliseconds quiesce) {
    if (!isConnected()) return Result<void>::ok();
    impl_->transitionState(ConnectionState::Disconnecting);
    try {
        impl_->client->disconnect(quiesce)->wait();
        impl_->transitionState(ConnectionState::Disconnected);
        impl_->metrics->setConnected(false);
        return Result<void>::ok();
    } catch (const ::mqtt::exception& e) {
        return Result<void>::err(ConnectionException{ErrorCode::InternalError,
            std::string("Disconnect failed: ") + e.what()});
    }
}

Result<void> MqttPublisher::reconnect() {
    if (isConnected()) disconnect();
    return connect();
}

Result<void> MqttPublisher::publish(const Message& msg) {
    if (!isConnected())
        return Result<void>::err(PublishException{ErrorCode::NotConnected, "Not connected"});

    const auto t0 = std::chrono::steady_clock::now();
    try {
        auto pmsg = ::mqtt::make_message(msg.topic,
                                          msg.payload.data(), msg.payload.size(),
                                          msg.qos, msg.retained);
        auto tok = impl_->client->publish(pmsg);
        tok->wait_for(impl_->config.ackTimeout);
        if (!tok->is_complete()) {
            impl_->metrics->recordPublishFail();
            return Result<void>::err(PublishException{ErrorCode::PublishTimeout,
                "Publish ACK timed out on: " + msg.topic});
        }
        impl_->metrics->recordPublished();
        impl_->metrics->recordPublishLatency(std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now() - t0));
        return Result<void>::ok();
    } catch (const ::mqtt::exception& e) {
        impl_->metrics->recordPublishFail();
        return Result<void>::err(PublishException{ErrorCode::PublishFailed,
            std::string("Publish failed: ") + e.what()});
    }
}

Result<int> MqttPublisher::publishAsync(Message msg, PublishAckCallback cb) {
    if (!isConnected() && !impl_->config.offlineBufferingEnabled)
        return Result<int>::err(PublishException{ErrorCode::NotConnected, "Not connected"});
    try {
        impl_->callbacks->ackCallback = std::move(cb);
        auto pmsg = ::mqtt::make_message(msg.topic,
                                          msg.payload.data(), msg.payload.size(),
                                          msg.qos, msg.retained);
        auto tok = impl_->client->publish(pmsg, nullptr, *impl_->callbacks);
        impl_->metrics->recordPublished();
        return Result<int>::ok(tok->get_message_id());
    } catch (const ::mqtt::exception& e) {
        impl_->metrics->recordPublishFail();
        return Result<int>::err(PublishException{ErrorCode::PublishFailed,
            std::string("Async publish failed: ") + e.what()});
    }
}

Result<void> MqttPublisher::flush(std::chrono::milliseconds /*timeout*/) {
    return Result<void>::ok();
}

void MqttPublisher::setDefaultQoS(int qos)          { impl_->defaultQos      = qos;      }
void MqttPublisher::setDefaultRetained(bool retained) { impl_->defaultRetained = retained; }

ConnectionState MqttPublisher::state() const noexcept  { return impl_->state.load(); }
bool MqttPublisher::isConnected() const noexcept {
    return impl_->state.load() == ConnectionState::Connected;
}
std::shared_ptr<Metrics> MqttPublisher::metrics() const noexcept { return impl_->metrics; }

// ── Reconnect logic ───────────────────────────────────────────────────────────
void MqttPublisher::Impl::scheduleReconnect(MqttPublisher& owner) {
    {
        std::lock_guard lock(reconnectMtx);
        reconnectRequested = true;
        reconnectCv.notify_one();
    }
    if (!reconnectThread.joinable()) {
        reconnectThread = std::jthread([this, &owner](std::stop_token stop) {
            auto delay   = config.reconnect.initialDelay;
            uint32_t attempt = 0;
            std::mt19937_64 rng{std::random_device{}()};

            while (!stop.stop_requested()) {
                {
                    std::unique_lock lock(reconnectMtx);
                    reconnectCv.wait(lock, [&] { return reconnectRequested || stop.stop_requested(); });
                    if (stop.stop_requested()) break;
                    reconnectRequested = false;
                }
                if (state == ConnectionState::Connected) break;

                ++attempt;
                if (config.reconnect.maxRetries > 0 && attempt > config.reconnect.maxRetries) {
                    MQTT_LOG_ERROR("Publisher exhausted reconnect retries after {}", attempt - 1);
                    transitionState(ConnectionState::Failed);
                    break;
                }

                MQTT_LOG_INFO("Publisher reconnect #{} in {}ms", attempt, delay.count());
                std::this_thread::sleep_for(delay);

                if (auto r = owner.connect(); r) {
                    MQTT_LOG_INFO("Publisher reconnected on attempt #{}", attempt);
                    break;
                } else {
                    MQTT_LOG_WARN("Reconnect #{} failed: {}", attempt, r.error().message());
                }

                delay = std::chrono::milliseconds{
                    static_cast<long long>(delay.count() * config.reconnect.backoffMultiplier)};
                if (delay > config.reconnect.maxDelay) delay = config.reconnect.maxDelay;
                if (config.reconnect.jitter) {
                    std::uniform_int_distribution<long long> jit(0, delay.count() / 4);
                    delay += std::chrono::milliseconds{jit(rng)};
                }
                // re-arm
                std::lock_guard lock(reconnectMtx);
                reconnectRequested = true;
                reconnectCv.notify_one();
            }
        });
    }
}

} // namespace mqtt
