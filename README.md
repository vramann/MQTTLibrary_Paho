# MQTT Library

A production-grade C++20 MQTT client library for Linux, optimised for automotive and embedded deployments. Supports MQTT 3.1.1 and 5.0, TLS 1.2/1.3, automatic reconnection with exponential backoff, and zero dynamic allocation in hot paths.

---

## Features

- **MQTT 3.1.1 and 5.0** — switch version per connection via `ConnectionConfig::mqttVersion`
- **PIMPL isolation** — Paho headers never appear in public API; IDE-friendly before any build
- **`Result<T>`** error type — no exceptions from public APIs; all failures are values
- **Reconnect with backoff** — jittered exponential backoff in a `std::jthread`, fully configurable
- **Wildcard subscriptions** — MQTT §4.7-compliant `+` (single-level) and `#` (multi-level) matching
- **TLS mutual auth** — PEM and PKCS#12 bundles, configurable cipher lists
- **Structured logging** — spdlog with rotating file sink; compile-time strip in release
- **Lock-free metrics** — EMA latency, publish/receive/drop counters via `std::atomic`
- **YAML + JSON config** — auto-detected by file extension

---

## Requirements

| Dependency | Version | Source |
|---|---|---|
| CMake | ≥ 3.22 | system |
| GCC / Clang | C++20 capable (GCC ≥ 11, Clang ≥ 13) | system |
| OpenSSL | any | `libssl-dev` |
| Paho MQTT C | 1.3.13 | FetchContent |
| Paho MQTT C++ | 1.4.1 | FetchContent |
| spdlog | 1.14.1 | FetchContent |
| nlohmann/json | 3.11.3 | FetchContent |
| yaml-cpp | 0.8.0 | FetchContent |
| GoogleTest | 1.14.0 | FetchContent (tests only) |

All library dependencies are downloaded automatically by CMake at configure time. Only the system packages below need manual installation.

---

## Quick start

### 1. Install system prerequisites

```bash
cd mqtt-library
./scripts/install_deps.sh
```

This installs: `build-essential cmake git libssl-dev ca-certificates pkg-config ninja-build`

### 2. Configure and build

```bash
cmake --preset debug
cmake --build build --parallel
```

### 3. Run tests

```bash
ctest --preset debug
```

Expected output:

```
100% tests passed, 0 tests failed out of 18
Total Test time (real) =   0.05 sec
```

---

## Build configurations

Three presets are defined in [`CMakePresets.json`](CMakePresets.json).

### Debug (default for development)

Includes full debug symbols, assertions, test suite, and example binaries.

```bash
cmake --preset debug
cmake --build build --parallel
ctest --preset debug
```

Output directory: `build/`

### Release

Optimised (`-O2`), no test suite, smaller binary. Use for deployment.

```bash
cmake --preset release
cmake --build build-release --parallel
```

Output directory: `build-release/`

### ASan + UBSan (memory and undefined-behaviour checks)

Instruments the library and tests with AddressSanitizer and UndefinedBehaviourSanitizer. Run this before merging any change that touches memory management or pointer arithmetic.

```bash
cmake --preset asan
cmake --build build-asan --parallel
ctest --preset debug --build-dir build-asan
```

Output directory: `build-asan/`

### Manual CMake options

Override any option when not using presets:

| Option | Default | Description |
|---|---|---|
| `MQTT_BUILD_TESTS` | `ON` | Build GoogleTest unit tests |
| `MQTT_BUILD_EXAMPLES` | `ON` | Build publisher/subscriber example binaries |
| `MQTT_ENABLE_ASAN` | `OFF` | AddressSanitizer |
| `MQTT_ENABLE_TSAN` | `OFF` | ThreadSanitizer |
| `MQTT_ENABLE_UBSAN` | `OFF` | UndefinedBehaviourSanitizer |

```bash
cmake -B build-custom -DMQTT_BUILD_TESTS=OFF -DMQTT_ENABLE_TSAN=ON
cmake --build build-custom --parallel
```

---

## Running the examples

The examples require a running MQTT broker. The fastest path is the provided Docker Compose stack.

### Option A — Docker Compose (broker + publisher + subscriber)

```bash
docker compose -f docker/docker-compose.yml up --build
```

This starts:
- **`mqtt-broker`** — Eclipse Mosquitto 2.0, anonymous access on port 1883
- **`mqtt-publisher`** — publishes `{"seq":N,"ts":T}` to `mqtt/test` every second
- **`mqtt-subscriber`** — prints every message received on `mqtt/#`

Stop with `Ctrl+C`.

### Option B — Local broker (Mosquitto)

```bash
# Install and start Mosquitto
sudo apt-get install -y mosquitto
mosquitto -c docker/mosquitto/mosquitto.conf &

# Run publisher (reads configs/default.yaml by default)
./build/examples/single_publisher/single_publisher

# In another terminal — run subscriber
./build/examples/single_subscriber/single_subscriber
```

### Option C — Custom broker address

Pass a config file as the first argument:

```bash
./build/examples/single_publisher/single_publisher /path/to/my-config.yaml
./build/examples/single_subscriber/single_subscriber /path/to/my-config.yaml
```

---

## Configuration reference

The library loads configuration from YAML (`.yaml` / `.yml`) or JSON (`.json`), auto-detected by extension.

```yaml
# configs/default.yaml — annotated

broker:
  host: localhost          # hostname or IP of the broker
  port: 1883               # 1883 = plain TCP, 8883 = TLS

# Uncomment to enable TLS
# tls:
#   enabled: true
#   ca_cert:     certs/ca.pem
#   client_cert: certs/client.pem   # mTLS (optional)
#   client_key:  certs/client.key   # mTLS (optional)
#   verify_peer: true               # always true in production

client_id: ""              # empty = auto-generated (uuid-style)
mqtt_version: 4            # 4 = MQTT 3.1.1 | 5 = MQTT 5.0
clean_session: true
keepalive: 60              # seconds

connect_timeout_ms: 10000

reconnect:
  enabled: true
  max_retries: 0           # 0 = retry forever
  initial_delay_ms: 1000
  max_delay_ms: 60000
  backoff_multiplier: 2.0  # doubles each attempt, capped at max_delay_ms

publisher:
  default_topic: "mqtt/test"
  default_qos: 0           # 0 | 1 | 2
  queue_depth: 1000        # async publish buffer size

subscribers:
  - topics:
      - "mqtt/#"           # # = multi-level wildcard
      - "fleet/+/status"   # + = single-level wildcard
    qos: 0

logging:
  level: info              # trace | debug | info | warn | error | critical
  file: ""                 # empty = stdout only; path = rotating file (10 MB × 5)
```

Equivalent JSON:

```json
{
  "broker": { "host": "localhost", "port": 1883 },
  "client_id": "my-app",
  "mqtt_version": 4,
  "logging": { "level": "debug", "file": "/tmp/mqtt.log" }
}
```

---

## Publish / Subscribe API

### Publishing messages

```cpp
#include "mqtt/mqtt.hpp"

mqtt::ConnectionConfig cfg;
cfg.brokerUrls    = {"tcp://localhost:1883"};
cfg.clientId      = "my-publisher";
cfg.mqttVersion   = mqtt::MqttVersion::V311;
cfg.reconnect.enabled = true;

mqtt::MqttPublisher pub(cfg);

// Connect — returns Result<void>
if (auto r = pub.connect(); !r) {
    std::cerr << r.error().message() << "\n";
    return 1;
}

// Synchronous publish (blocks until broker ACK for QoS 1/2)
auto msg = mqtt::Message::fromString("sensors/temp", "23.5", /*qos=*/1);
if (auto r = pub.publish(msg); !r) {
    std::cerr << "Publish failed: " << r.error().message() << "\n";
}

// Fire-and-forget async publish
pub.publishAsync(msg, [](int token, mqtt::ErrorCode ec) {
    if (ec != mqtt::ErrorCode::Ok)
        std::cerr << "Async publish failed token=" << token << "\n";
});

// Metrics
auto snap = pub.metrics()->snapshot();
std::cout << "published=" << snap.messagesPublished
          << " failures=" << snap.publishFailures
          << " latency_ms=" << snap.avgPublishLatencyMs << "\n";

pub.disconnect();
```

### Subscribing to topics

```cpp
#include "mqtt/mqtt.hpp"

mqtt::ConnectionConfig cfg;
cfg.brokerUrls = {"tcp://localhost:1883"};
cfg.clientId   = "my-subscriber";

mqtt::MqttSubscriber sub(cfg);

if (auto r = sub.connect(); !r) {
    std::cerr << r.error().message() << "\n";
    return 1;
}

// Exact-topic subscription
sub.subscribe("sensors/temp", 1, [](mqtt::Message msg) {
    std::cout << msg.topic << ": " << msg.payloadAsString() << "\n";
});

// Wildcard subscription — matches sensors/temp, sensors/humidity, …
sub.subscribe("sensors/+", 0, [](mqtt::Message msg) {
    std::cout << "[wildcard] " << msg.topic << "\n";
});

// Multi-level wildcard — matches fleet/truck1/speed, fleet/truck2/fuel, …
sub.subscribe("fleet/#", 0, [](mqtt::Message msg) {
    const auto payload = msg.payloadAsString();
    // process telemetry
});

// Catch-all for any topic with no registered handler
sub.registerFallbackCallback([](mqtt::Message msg) {
    std::cerr << "Unhandled topic: " << msg.topic << "\n";
});

sub.startListening();

// … run until done …

sub.stopListening();
sub.disconnect();
```

### Loading config from file

```cpp
auto result = mqtt::ConfigLoader::loadFromFile("configs/default.yaml");
if (!result) {
    std::cerr << result.error().message() << "\n";
    return 1;
}

const auto& cfg = result.value();
mqtt::MqttPublisher pub(cfg.publisher.broker.connection,
                        cfg.publisher.broker.tls);
```

### TLS / mTLS

```cpp
mqtt::TlsConfig tls;
tls.enabled       = true;
tls.caCertFile    = "certs/ca.pem";
tls.clientCertFile = "certs/client.pem"; // optional — mTLS
tls.clientKeyFile  = "certs/client.key"; // optional — mTLS
tls.verifyPeer    = true;
tls.verifyHostname = true;

mqtt::MqttPublisher pub(cfg, tls);
```

### MQTT 5.0 user properties

```cpp
mqtt::Message msg;
msg.topic   = "vehicle/diagnostics";
msg.payload = { /* binary DTC bytes */ };
msg.qos     = 1;
msg.userProperties.push_back({"vin",     "1HGCM82633A123456"});
msg.userProperties.push_back({"version", "2.1.0"});
msg.messageExpiry = std::chrono::seconds{300};
msg.contentType   = "application/octet-stream";

pub.publish(msg);
```

---

## Testing

### Unit tests only (no broker required)

```bash
ctest --preset debug
```

Covers: `Result<T>` error types, `ConnectionConfig` defaults, `Message` round-trips, YAML and JSON config parsing.

### Run a specific test

```bash
./build/tests/mqtt_unit_tests --gtest_filter="ConfigLoaderTest.*"
```

### Verbose output

```bash
ctest --preset debug -V
```

### ASan test run (catches memory issues)

```bash
cmake --preset asan
cmake --build build-asan --parallel
./build-asan/tests/mqtt_unit_tests
```

### End-to-end pub/sub test (requires broker)

Start the Mosquitto broker, then run publisher and subscriber side-by-side:

```bash
# Terminal 1 — broker
mosquitto -v

# Terminal 2 — subscriber (subscribes to mqtt/#)
./build/examples/single_subscriber/single_subscriber

# Terminal 3 — publisher (sends {"seq":N,...} every second)
./build/examples/single_publisher/single_publisher
```

Expected subscriber output:

```
Subscribed to: mqtt/#
Listening. Press Ctrl+C to stop.
[mqtt/test] {"seq":0,"ts":"1716192000000"}
[mqtt/test] {"seq":1,"ts":"1716192001003"}
...
Stopped. Received=5 Dropped=0
```

---

## Project structure

```
mqtt-library/
├── include/mqtt/            # Public headers (no Paho includes)
│   ├── core/
│   │   ├── ConnectionConfig.hpp   # broker URLs, auth, reconnect policy
│   │   ├── ConnectionState.hpp    # enum + constexpr toString()
│   │   ├── Error.hpp              # ErrorCode enum, Result<T>, exception hierarchy
│   │   └── Message.hpp            # Message struct, Payload, MessageCallback
│   ├── transport/
│   │   └── TlsConfig.hpp          # TLS version, certs, cipher lists
│   ├── publisher/
│   │   ├── IPublisher.hpp         # Pure-virtual interface
│   │   └── MqttPublisher.hpp      # PIMPL implementation
│   ├── subscriber/
│   │   ├── ISubscriber.hpp        # Pure-virtual interface
│   │   └── MqttSubscriber.hpp     # PIMPL implementation
│   ├── config/
│   │   └── ConfigLoader.hpp       # AppConfig, YAML/JSON loader
│   ├── logging/
│   │   └── Logger.hpp             # Singleton, MQTT_LOG_* macros
│   ├── monitoring/
│   │   └── Metrics.hpp            # Lock-free atomic counters, EMA latency
│   └── mqtt.hpp                   # Umbrella header
├── src/                     # Implementation (.cpp) — Paho headers live here only
│   ├── publisher/MqttPublisher.cpp
│   ├── subscriber/MqttSubscriber.cpp
│   ├── config/ConfigLoader.cpp
│   └── logging/Logger.cpp
├── tests/
│   └── unit/                # GoogleTest unit tests (no broker required)
├── examples/
│   ├── single_publisher/    # Connect → publish loop → metrics on exit
│   └── single_subscriber/   # Connect → subscribe → print → metrics on exit
├── configs/
│   └── default.yaml         # Ready-to-use broker config
├── docker/
│   ├── Dockerfile           # Multi-stage: builder + minimal runtime
│   ├── docker-compose.yml   # broker + publisher + subscriber services
│   └── mosquitto/           # Mosquitto config (TCP 1883, WS 9001, TLS 8883)
├── cmake/
│   └── Findeclipse-paho-mqtt-c.cmake  # FetchContent shim
├── scripts/
│   ├── install_deps.sh      # Install system prerequisites
│   └── build.sh             # configure + build + test in one command
└── CMakePresets.json        # debug / release / asan presets
```

---

## Design notes

**PIMPL pattern** — `<mqtt/async_client.h>` (Paho) is included exclusively in `.cpp` files. Public headers are clean C++20 with no third-party types. This avoids namespace collisions (`namespace mqtt` is shared with Paho) and makes the library usable without installing Paho headers.

**`Result<T>` instead of exceptions** — All public API functions return `Result<void>` or `Result<T>`. Exceptions are caught at the Paho boundary and converted to error values. Hot paths (publish, dispatch) are exception-free.

**Reconnect thread** — A `std::jthread` with a `std::stop_token` handles reconnection. The destructor calls `request_stop()` and the thread exits cleanly without polling.

**Subscriber dispatch** — `message_arrived` callback runs on Paho's network thread. The handler table is protected by `std::shared_mutex` (many readers / one writer). Dispatch order: exact match → wildcard scan → fallback callback → drop + count.

**Metrics** — All counters are `std::atomic<uint64_t>`. Latency is an exponential moving average (α = 0.1) stored as `std::atomic<double>`. No locks, no allocations.
