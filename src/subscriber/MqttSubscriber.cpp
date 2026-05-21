#include "mqtt/subscriber/MqttSubscriber.hpp"
#include "mqtt/logging/Logger.hpp"
#include "mqtt/monitoring/Metrics.hpp"

#include <mqtt/async_client.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <random>
#include <shared_mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>

namespace mqtt {

// ── Paho callback adapter ──────────────────────────────────────────────────────
class PahoSubscribeCallbacks : public ::mqtt::callback {
public:
    explicit PahoSubscribeCallbacks(MqttSubscriber::Impl& owner) : owner_(owner) {}

    void connected(const std::string& cause) override;
    void connection_lost(const std::string& cause) override;
    void message_arrived(::mqtt::const_message_ptr msg) override;
    void delivery_complete(::mqtt::delivery_token_ptr) override {}

private:
    MqttSubscriber::Impl& owner_;
};

// ── PIMPL struct ──────────────────────────────────────────────────────────────
struct MqttSubscriber::Impl {
    ConnectionConfig config;
    TlsConfig        tlsConfig;

    std::unique_ptr<::mqtt::async_client>       client;
    std::unique_ptr<PahoSubscribeCallbacks>     callbacks;
    std::shared_ptr<Metrics>                    metrics;

    std::atomic<ConnectionState>                state{ConnectionState::Disconnected};

    struct TopicSubscription {
        int             qos;
        MessageCallback callback;
    };

    mutable std::shared_mutex                                     subsMtx;
    std::unordered_map<std::string, TopicSubscription>            subscriptions;
    MessageCallback                                               fallbackCallback;

    std::jthread                                                  reconnectThread;
    std::mutex                                                    reconnectMtx;
    std::condition_variable                                       reconnectCv;
    bool                                                          reconnectRequested{false};

    void transitionState(ConnectionState s) {
        const auto prev = state.exchange(s);
        if (prev != s)
            MQTT_LOG_DEBUG("Subscriber: {} → {}", toString(prev), toString(s));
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

    void resubscribeAll() {
        std::shared_lock lock(subsMtx);
        for (const auto& [topic, sub] : subscriptions) {
            try {
                client->subscribe(topic, sub.qos)->wait_for(config.ackTimeout);
                MQTT_LOG_INFO("Re-subscribed to '{}' QoS={}", topic, sub.qos);
            } catch (const ::mqtt::exception& e) {
                MQTT_LOG_ERROR("Re-subscribe failed '{}': {}", topic, e.what());
            }
        }
    }

    void dispatchMessage(const ::mqtt::const_message_ptr& pahoMsg) {
        metrics->recordReceived();

        Message msg;
        msg.topic    = pahoMsg->get_topic();
        msg.retained = pahoMsg->is_retained();
        msg.qos      = pahoMsg->get_qos();
        const auto& pl = pahoMsg->get_payload();
        msg.payload.assign(
            reinterpret_cast<const uint8_t*>(pl.data()),
            reinterpret_cast<const uint8_t*>(pl.data()) + pl.size());

        MessageCallback cb;
        {
            std::shared_lock lock(subsMtx);
            auto it = subscriptions.find(msg.topic);
            if (it != subscriptions.end()) {
                cb = it->second.callback;
            } else {
                for (const auto& [pattern, sub] : subscriptions) {
                    if (topicMatchesFilter(msg.topic, pattern)) {
                        cb = sub.callback;
                        break;
                    }
                }
                if (!cb && fallbackCallback) cb = fallbackCallback;
            }
        }

        if (cb) {
            try { cb(std::move(msg)); }
            catch (const std::exception& e) {
                MQTT_LOG_ERROR("Callback exception on '{}': {}", pahoMsg->get_topic(), e.what());
            }
        } else {
            MQTT_LOG_WARN("No handler for topic '{}'", pahoMsg->get_topic());
            metrics->recordDropped();
        }
    }

    static bool topicMatchesFilter(const std::string& topic, const std::string& filter) {
        size_t ti = 0, fi = 0;
        while (fi < filter.size() && ti < topic.size()) {
            if (filter[fi] == '#') return true;
            if (filter[fi] == '+') {
                while (ti < topic.size() && topic[ti] != '/') ++ti;
                ++fi;
            } else if (filter[fi] == topic[ti]) {
                ++fi; ++ti;
            } else {
                return false;
            }
        }
        // consume trailing '#'
        if (fi < filter.size() && filter[fi] == '#') return true;
        return fi == filter.size() && ti == topic.size();
    }

    void scheduleReconnect(MqttSubscriber& owner) {
        {
            std::lock_guard lock(reconnectMtx);
            reconnectRequested = true;
            reconnectCv.notify_one();
        }
        if (!reconnectThread.joinable()) {
            reconnectThread = std::jthread([this, &owner](std::stop_token stop) {
                auto delay = config.reconnect.initialDelay;
                uint32_t attempt = 0;
                std::mt19937_64 rng{std::random_device{}()};

                while (!stop.stop_requested()) {
                    {
                        std::unique_lock lock(reconnectMtx);
                        reconnectCv.wait(lock, [&] {
                            return reconnectRequested || stop.stop_requested();
                        });
                        if (stop.stop_requested()) break;
                        reconnectRequested = false;
                    }
                    if (state == ConnectionState::Connected) break;

                    ++attempt;
                    if (config.reconnect.maxRetries > 0 && attempt > config.reconnect.maxRetries) {
                        MQTT_LOG_ERROR("Subscriber exhausted reconnect retries after {}", attempt - 1);
                        transitionState(ConnectionState::Failed);
                        break;
                    }

                    MQTT_LOG_INFO("Subscriber reconnect #{} in {}ms", attempt, delay.count());
                    std::this_thread::sleep_for(delay);

                    if (auto r = owner.connect(); r) {
                        MQTT_LOG_INFO("Subscriber reconnected attempt #{}", attempt);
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
                    std::lock_guard lock(reconnectMtx);
                    reconnectRequested = true;
                    reconnectCv.notify_one();
                }
            });
        }
    }
};

// ── Callback implementations ───────────────────────────────────────────────────
void PahoSubscribeCallbacks::connected(const std::string& cause) {
    MQTT_LOG_INFO("Subscriber connected: {}", cause);
    owner_.transitionState(ConnectionState::Connected);
    owner_.metrics->setConnected(true);
    owner_.resubscribeAll();
}

void PahoSubscribeCallbacks::connection_lost(const std::string& cause) {
    MQTT_LOG_WARN("Subscriber connection lost: {}", cause);
    owner_.transitionState(ConnectionState::Reconnecting);
    owner_.metrics->setConnected(false);
    owner_.metrics->recordReconnect();
}

void PahoSubscribeCallbacks::message_arrived(::mqtt::const_message_ptr msg) {
    if (msg) owner_.dispatchMessage(msg);
}

// ── Constructor / Destructor ───────────────────────────────────────────────────
MqttSubscriber::MqttSubscriber(ConnectionConfig config, TlsConfig tlsConfig)
    : impl_(std::make_unique<Impl>())
{
    impl_->config    = std::move(config);
    impl_->tlsConfig = std::move(tlsConfig);
    impl_->metrics   = std::make_shared<Metrics>();

    if (impl_->config.brokerUrls.empty())
        throw std::invalid_argument("MqttSubscriber: brokerUrls must not be empty");

    if (impl_->config.clientId.empty()) {
        impl_->config.clientId = "mqtt-sub-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
    }

    impl_->client = std::make_unique<::mqtt::async_client>(
        impl_->config.brokerUrls[0], impl_->config.clientId,
        static_cast<int>(impl_->config.offlineBufferSize));

    impl_->callbacks = std::make_unique<PahoSubscribeCallbacks>(*impl_);
    impl_->client->set_callback(*impl_->callbacks);

    MQTT_LOG_INFO("MqttSubscriber created broker={} clientId={}",
                  impl_->config.brokerUrls[0], impl_->config.clientId);
}

MqttSubscriber::~MqttSubscriber() {
    try { stopListening(); } catch (...) {}
    if (isConnected()) {
        try { disconnect(std::chrono::milliseconds{1000}); } catch (...) {}
    }
    if (impl_->reconnectThread.joinable()) {
        impl_->reconnectThread.request_stop();
        impl_->reconnectCv.notify_all();
    }
}

// ── Public API ─────────────────────────────────────────────────────────────────
Result<void> MqttSubscriber::connect() {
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

Result<void> MqttSubscriber::disconnect(std::chrono::milliseconds quiesce) {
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

Result<void> MqttSubscriber::reconnect() {
    if (isConnected()) disconnect();
    return connect();
}

Result<void> MqttSubscriber::subscribe(const std::string& topic, int qos, MessageCallback callback) {
    {
        std::unique_lock lock(impl_->subsMtx);
        impl_->subscriptions[topic] = {qos, std::move(callback)};
    }
    if (!isConnected()) return Result<void>::ok();
    try {
        impl_->client->subscribe(topic, qos)->wait_for(impl_->config.ackTimeout);
        MQTT_LOG_INFO("Subscribed '{}' QoS={}", topic, qos);
        return Result<void>::ok();
    } catch (const ::mqtt::exception& e) {
        std::unique_lock lock(impl_->subsMtx);
        impl_->subscriptions.erase(topic);
        return Result<void>::err(SubscribeException{ErrorCode::SubscribeFailed,
            std::string("Subscribe failed '") + topic + "': " + e.what()});
    }
}

Result<void> MqttSubscriber::subscribe(const std::vector<std::string>& topics,
                                        int qos, MessageCallback callback) {
    for (const auto& t : topics) {
        if (auto r = subscribe(t, qos, callback); !r) return r;
    }
    return Result<void>::ok();
}

Result<void> MqttSubscriber::unsubscribe(const std::string& topic) {
    { std::unique_lock lock(impl_->subsMtx); impl_->subscriptions.erase(topic); }
    if (!isConnected()) return Result<void>::ok();
    try {
        impl_->client->unsubscribe(topic)->wait_for(impl_->config.ackTimeout);
        return Result<void>::ok();
    } catch (const ::mqtt::exception& e) {
        return Result<void>::err(SubscribeException{ErrorCode::UnsubscribeFailed,
            std::string("Unsubscribe failed '") + topic + "': " + e.what()});
    }
}

Result<void> MqttSubscriber::unsubscribe(const std::vector<std::string>& topics) {
    for (const auto& t : topics) {
        if (auto r = unsubscribe(t); !r) return r;
    }
    return Result<void>::ok();
}

void MqttSubscriber::registerFallbackCallback(MessageCallback callback) {
    std::unique_lock lock(impl_->subsMtx);
    impl_->fallbackCallback = std::move(callback);
}

Result<void> MqttSubscriber::startListening() { return Result<void>::ok(); }
Result<void> MqttSubscriber::stopListening()  { return Result<void>::ok(); }

ConnectionState MqttSubscriber::state() const noexcept { return impl_->state.load(); }
bool MqttSubscriber::isConnected() const noexcept {
    return impl_->state.load() == ConnectionState::Connected;
}
std::shared_ptr<Metrics> MqttSubscriber::metrics() const noexcept { return impl_->metrics; }

} // namespace mqtt
