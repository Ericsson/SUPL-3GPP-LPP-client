#include "ntrip_source.hpp"

#include <loglet/loglet.hpp>

#include <arpa/inet.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

LOGLET_MODULE(ntrip_source);
#define LOGLET_CURRENT_MODULE &LOGLET_MODULE_REF(ntrip_source)

static constexpr double DEG_TO_RAD = M_PI / 180.0;
static constexpr double EARTH_R_M  = 6371000.0;

static void scrub(std::string& value) {
    if (!value.empty()) explicit_bzero(&value[0], value.size());
    value.clear();
}

NtripSource::NtripSource(NtripConfig config, DataCallback on_data,
                         LocationProvider location_provider)
    : mConfig(std::move(config)), mOnData(std::move(on_data)),
      mLocationProvider(std::move(location_provider)), mPollTask(std::chrono::milliseconds(100)),
      mReconnectTask(std::chrono::seconds(mConfig.reconnect_interval_s)),
      mPositionTask(std::chrono::seconds(mConfig.position_interval_s)) {
    mPollTask.callback = [this] {
        poll();
        if (mSocket >= 0) mPollTask.restart();
    };
    mReconnectTask.callback = [this] {
        mReconnectTask.cancel();
        connect();
    };
    mPositionTask.callback = [this] {
        send_nmea();
        if (mSocket >= 0) mPositionTask.restart();
    };
}

NtripSource::~NtripSource() {
    disconnect();
    scrub(mConfig.password);
}

bool NtripSource::schedule(scheduler::Scheduler&) {
    mReconnectTask.set_duration(std::chrono::milliseconds(0));
    mReconnectTask.schedule();
    return true;
}

void NtripSource::connect() {
    disconnect();

    struct addrinfo hints{}, *res = nullptr;
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    auto port_str     = std::to_string(mConfig.port);
    if (getaddrinfo(mConfig.host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        WARNF("NTRIP: failed to resolve %s", mConfig.host.c_str());
        schedule_reconnect();
        return;
    }

    mSocket = ::socket(AF_INET, SOCK_STREAM, 0);
    if (mSocket < 0) {
        freeaddrinfo(res);
        schedule_reconnect();
        return;
    }

    auto timeout_s = mConfig.timeout_s > 0 ? mConfig.timeout_s : 30;
    auto flags     = ::fcntl(mSocket, F_GETFL, 0);
    ::fcntl(mSocket, F_SETFL, flags | O_NONBLOCK);
    auto connected = ::connect(mSocket, res->ai_addr, res->ai_addrlen);
    if (connected < 0 && errno == EINPROGRESS) {
        pollfd pfd{};
        pfd.fd     = mSocket;
        pfd.events = POLLOUT;
        if (::poll(&pfd, 1, timeout_s * 1000) == 1) {
            int       error  = 0;
            socklen_t length = sizeof(error);
            if (::getsockopt(mSocket, SOL_SOCKET, SO_ERROR, &error, &length) == 0 && error == 0) {
                connected = 0;
            }
        }
    }
    ::fcntl(mSocket, F_SETFL, flags);

    if (connected < 0) {
        freeaddrinfo(res);
        ::close(mSocket);
        mSocket = -1;
        WARNF("NTRIP: failed to connect to %s:%u", mConfig.host.c_str(), mConfig.port);
        schedule_reconnect();
        return;
    }
    freeaddrinfo(res);
    mHeaderDone = false;

    if (mConfig.tls) {
        timeval timeout{};
        timeout.tv_sec = timeout_s;
        ::setsockopt(mSocket, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        ::setsockopt(mSocket, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

        supl::TlsConfig tls_config{};
        tls_config.enabled = true;
        mTls               = supl::create_tls_backend(tls_config);
        if (!mTls) {
            ERRORF("NTRIP: TLS requested but unavailable, refusing to connect in cleartext");
            disconnect();
            schedule_reconnect();
            return;
        }

        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout.tv_sec);
        for (;;) {
            auto result = mTls->handshake(mSocket, mConfig.host);
            if (result == supl::TlsBackend::HandshakeResult::Ok) break;
            if (result == supl::TlsBackend::HandshakeResult::Error ||
                std::chrono::steady_clock::now() >= deadline) {
                WARNF("NTRIP: TLS handshake with %s:%u failed", mConfig.host.c_str(), mConfig.port);
                disconnect();
                schedule_reconnect();
                return;
            }

            pollfd pfd{};
            pfd.fd     = mSocket;
            pfd.events = result == supl::TlsBackend::HandshakeResult::WantWrite ? POLLOUT : POLLIN;
            ::poll(&pfd, 1, 1000);
        }
    } else if (!mConfig.username.empty()) {
        WARNF("NTRIP: sending credentials without TLS (use --ntrip-tls)");
    }

    // Randomise offset per connection
    if (mConfig.position_offset_m > 0) {
        double angle = mOffsetAngle(mRng);
        double dist  = mOffsetDist(mRng) * mConfig.position_offset_m;
        mOffsetLatM  = dist * std::cos(angle);
        mOffsetLonM  = dist * std::sin(angle);
    }

    // HTTP NTRIP request
    std::string req = "GET /" + mConfig.mountpoint + " HTTP/1.0\r\n" + "Host: " + mConfig.host +
                      "\r\n" + "Ntrip-Version: Ntrip/2.0\r\n" +
                      "User-Agent: SUPL-3GPP-LPP-client\r\n";
    if (!mConfig.username.empty()) {
        std::string        creds = mConfig.username + ":" + mConfig.password;
        static char const* b64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string        enc;
        for (size_t i = 0; i < creds.size(); i += 3) {
            uint32_t v = (uint8_t)creds[i] << 16;
            if (i + 1 < creds.size()) v |= (uint8_t)creds[i + 1] << 8;
            if (i + 2 < creds.size()) v |= (uint8_t)creds[i + 2];
            enc += b64[(v >> 18) & 63];
            enc += b64[(v >> 12) & 63];
            enc += (i + 1 < creds.size()) ? b64[(v >> 6) & 63] : '=';
            enc += (i + 2 < creds.size()) ? b64[v & 63] : '=';
        }
        req += "Authorization: Basic " + enc + "\r\n";
        scrub(creds);
        scrub(enc);
    }
    req += "\r\n";
    auto sent = send_all(req.c_str(), req.size());
    scrub(req);

    ::fcntl(mSocket, F_SETFL, flags | O_NONBLOCK);

    if (!sent) {
        WARNF("NTRIP: failed to send request");
        disconnect();
        schedule_reconnect();
        return;
    }

    if (mConfig.position_mode != NtripConfig::PositionMode::None) send_nmea();

    mLastReceive = std::chrono::steady_clock::now();
    mPollTask.schedule();

    if (mConfig.position_mode != NtripConfig::PositionMode::None &&
        mConfig.position_interval_s > 0) {
        mPositionTask.set_duration(std::chrono::seconds(mConfig.position_interval_s));
        mPositionTask.schedule();
    }

    INFOF("NTRIP: connected to %s:%u/%s", mConfig.host.c_str(), mConfig.port,
          mConfig.mountpoint.c_str());
}

void NtripSource::disconnect() {
    mPollTask.cancel();
    mPositionTask.cancel();
    if (mTls) {
        mTls->shutdown();
        mTls.reset();
    }
    if (mSocket >= 0) {
        ::close(mSocket);
        mSocket = -1;
    }
}

void NtripSource::schedule_reconnect() {
    mReconnectTask.set_duration(std::chrono::seconds(mConfig.reconnect_interval_s));
    mReconnectTask.schedule();
}

void NtripSource::poll() {
    if (mSocket < 0) return;

    uint8_t buf[4096];
    ssize_t n = 0;
    if (mTls) {
        auto result = mTls->read(buf, sizeof(buf));
        switch (result.status) {
        case supl::TlsBackend::IoStatus::Ok: n = result.bytes; break;
        case supl::TlsBackend::IoStatus::WantRead:
        case supl::TlsBackend::IoStatus::WantWrite: check_timeout(); return;
        case supl::TlsBackend::IoStatus::Closed: n = 0; break;
        case supl::TlsBackend::IoStatus::Error: n = -1; break;
        }
        if (n < 0) errno = 0;
    } else {
        n = ::recv(mSocket, buf, sizeof(buf), MSG_DONTWAIT);
    }
    if (n < 0) {
        if (!mTls && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            check_timeout();
            return;
        }
        WARNF("NTRIP: read error, reconnecting");
        disconnect();
        schedule_reconnect();
        return;
    }
    if (n == 0) {
        WARNF("NTRIP: connection closed, reconnecting");
        disconnect();
        schedule_reconnect();
        return;
    }

    mLastReceive = std::chrono::steady_clock::now();

    size_t offset = 0;
    if (!mHeaderDone) {
        for (size_t i = 0; i + 3 < (size_t)n; i++) {
            if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
                offset      = i + 4;
                mHeaderDone = true;
                break;
            }
        }
        if (!mHeaderDone) return;
    }

    if (offset < (size_t)n && mOnData) mOnData(buf + offset, (size_t)n - offset);
}

void NtripSource::check_timeout() {
    if (mConfig.timeout_s <= 0) return;
    auto idle = std::chrono::steady_clock::now() - mLastReceive;
    if (idle < std::chrono::seconds(mConfig.timeout_s)) return;
    WARNF("NTRIP: no data for %d seconds, reconnecting", mConfig.timeout_s);
    disconnect();
    schedule_reconnect();
}

void NtripSource::apply_bias(double& lat, double& lon) const {
    if (mConfig.position_round_deg > 0) {
        lat = std::round(lat / mConfig.position_round_deg) * mConfig.position_round_deg;
        lon = std::round(lon / mConfig.position_round_deg) * mConfig.position_round_deg;
    }
    if (mConfig.position_offset_m > 0 && mOffsetLatM != 0.0) {
        lat += mOffsetLatM / EARTH_R_M * (180.0 / M_PI);
        lon += mOffsetLonM / (EARTH_R_M * std::cos(lat * DEG_TO_RAD)) * (180.0 / M_PI);
    }
}

std::string NtripSource::build_gga() const {
    double lat = mConfig.latitude;
    double lon = mConfig.longitude;
    double alt = mConfig.altitude;

    auto has_position =
        mConfig.position_mode == NtripConfig::PositionMode::Fixed || lat != 0.0 || lon != 0.0;
    if (mConfig.position_mode == NtripConfig::PositionMode::Internal && mLocationProvider) {
        auto loc = mLocationProvider();
        if (loc.has_value() && loc.const_value().location.has_value()) {
            auto const& shape = loc.const_value().location.const_value();
            lat               = shape.latitude();
            lon               = shape.longitude();
            if (shape.kind == lpp::LocationShape::Kind::
                                  HighAccuracyEllipsoidPointWithAltitudeAndUncertaintyEllipsoid) {
                alt = shape.altitude();
            }
            has_position = true;
        }
    }
    if (!has_position || !std::isfinite(lat) || !std::isfinite(lon)) return {};

    apply_bias(lat, lon);

    // Split into whole degrees and minutes using integer micro-minutes so that rounding can never
    // produce a "60.000000" minutes field
    auto split = [](double value, long long& deg, double& min) {
        auto micro_min = std::llround(std::fabs(value) * 60.0e6);
        deg            = micro_min / 60000000LL;
        min            = static_cast<double>(micro_min % 60000000LL) / 1.0e6;
    };
    char      lat_hem = lat >= 0 ? 'N' : 'S';
    char      lon_hem = lon >= 0 ? 'E' : 'W';
    long long lat_deg, lon_deg;
    double    lat_min, lon_min;
    split(lat, lat_deg, lat_min);
    split(lon, lon_deg, lon_min);

    timeval now{};
    ::gettimeofday(&now, nullptr);
    struct tm utc{};
    ::gmtime_r(&now.tv_sec, &utc);

    char buf[128];
    snprintf(buf, sizeof(buf),
             "$GPGGA,%02d%02d%02d.%02ld,%02lld%09.6f,%c,%03lld%09.6f,%c,1,08,1.0,%.1f,M,0.0,M,,",
             utc.tm_hour, utc.tm_min, utc.tm_sec, static_cast<long>(now.tv_usec / 10000), lat_deg,
             lat_min, lat_hem, lon_deg, lon_min, lon_hem, alt);

    uint8_t cs = 0;
    for (int i = 1; buf[i] && buf[i] != '*'; i++)
        cs ^= (uint8_t)buf[i];

    char result[160];
    snprintf(result, sizeof(result), "%s*%02X\r\n", buf, cs);
    return result;
}

void NtripSource::send_nmea() {
    if (mSocket < 0) return;
    auto gga = build_gga();
    if (gga.empty()) {
        DEBUGF("NTRIP: no position available, GGA not sent");
        return;
    }
    if (!send_all(gga.c_str(), gga.size())) {
        WARNF("NTRIP: failed to send position, reconnecting");
        disconnect();
        schedule_reconnect();
    }
}

bool NtripSource::send_all(void const* data, size_t length) {
    auto ptr       = static_cast<uint8_t const*>(data);
    auto remaining = length;
    while (remaining > 0) {
        if (mTls) {
            auto result = mTls->write(ptr, static_cast<int>(remaining));
            if (result.status == supl::TlsBackend::IoStatus::Ok) {
                ptr += result.bytes;
                remaining -= static_cast<size_t>(result.bytes);
                continue;
            }
            if (result.status == supl::TlsBackend::IoStatus::WantRead ||
                result.status == supl::TlsBackend::IoStatus::WantWrite) {
                pollfd pfd{};
                pfd.fd = mSocket;
                pfd.events =
                    result.status == supl::TlsBackend::IoStatus::WantWrite ? POLLOUT : POLLIN;
                if (::poll(&pfd, 1, 1000) > 0) continue;
            }
            return false;
        } else {
            auto n = ::send(mSocket, ptr, remaining, MSG_NOSIGNAL);
            if (n > 0) {
                ptr += n;
                remaining -= static_cast<size_t>(n);
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
                pollfd pfd{};
                pfd.fd     = mSocket;
                pfd.events = POLLOUT;
                if (::poll(&pfd, 1, 1000) > 0) continue;
            }
            return false;
        }
    }
    return true;
}
