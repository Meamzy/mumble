// Included in Messages.cpp, where the authenticated plugin-message handler lives.
#include "ScreenShareRelay.h"
#include <QHostAddress>
#include <QTimer>
#include <limits>

namespace {
std::optional<screen_share::MediaEndpoint> screenShareEndpoint() {
    bool portOk = false;
    const auto port = qEnvironmentVariableIntValue("MUMBLE_SCREEN_SHARE_PORT", &portOk);
    if (!portOk || port < 1024 || port > 65535) return std::nullopt;
    const auto bind = qEnvironmentVariable("MUMBLE_SCREEN_SHARE_BIND_ADDRESS", QStringLiteral("127.0.0.1"));
    const auto advertise = qEnvironmentVariable("MUMBLE_SCREEN_SHARE_ADVERTISE_ADDRESS", bind);
    auto unicast = [](const QString &text) {
        QHostAddress address;
        if (!address.setAddress(text) || address.protocol() != QAbstractSocket::IPv4Protocol ||
            address.toString() != text) return false;
        const auto first = address.toIPv4Address() >> 24;
        return first > 0 && first < 224;
    };
    if (!unicast(bind) || !unicast(advertise) || QHostAddress(bind).isLoopback() != QHostAddress(advertise).isLoopback())
        return std::nullopt;
    return screen_share::MediaEndpoint{static_cast<uint16_t>(port), bind.toStdString(), advertise.toStdString()};
}

void waitForScreenShareAnswer(QObject *owner, std::weak_ptr<screen_share::Member> pending,
                              unsigned remaining, std::function<void(screen_share::Json)> reply,
                              std::function<void()> abort) {
    QTimer::singleShot(50, owner, [owner, pending, remaining, reply, abort] {
        const auto member = pending.lock();
        if (!member || !member->active) return;
        if (member->connection->gatheringState() == rtc::PeerConnection::GatheringState::Complete) {
            const auto answer = member->connection->localDescription();
            if (answer) {
                try {
                    reply({{"type", "answer"}, {"sdp", member->endpoint.answerSdp(*answer)}});
                    return;
                } catch (const std::exception &) {}
            }
        } else if (remaining > 1) {
            waitForScreenShareAnswer(owner, pending, remaining - 1, reply, abort);
            return;
        }
        reply({{"type", "error"}, {"error", "The server could not prepare its media connection."}});
        abort();
    });
}
}

void Server::screenShareLeave(unsigned int session) {
    if (screenShareRelay) screenShareRelay->leave(session);
}

void Server::screenShareMessage(ServerUser *user, const std::string &data) {
    if (user->sState != ServerUser::Authenticated || data.size() > screen_share::MaxSignal || !user->cChannel) return;
    using Json = screen_share::Json;
    Json request;
    try {
        request = Json::parse(data, [](int depth, Json::parse_event_t event, Json &) {
            if (depth > 1 || event == Json::parse_event_t::array_start ||
                (depth && event == Json::parse_event_t::object_start))
                throw std::invalid_argument("Expected a flat signaling message.");
            return true;
        }, false);
    } catch (const std::exception &) { return; }
    if (!request.is_object() || !request.contains("id") || !request["id"].is_string()) return;
    const auto id = request["id"].get<std::string>();
    if (id.size() != 24 || id.find_first_not_of("0123456789abcdef") != std::string::npos) return;
    const auto session = user->uiSession;
    const auto channel = user->cChannel->iId;
    auto reply = [this, user, session, channel, id](screen_share::Json body) {
        if (qhUsers.value(session) != user || user->sState != ServerUser::Authenticated ||
            !user->cChannel || user->cChannel->iId != channel) return;
        body["id"] = id;
        const auto payload = body.dump();
        if (payload.size() > screen_share::MaxSignal) return;
        MumbleProto::PluginDataTransmission response;
        response.set_sendersession(session);
        response.set_dataid(screen_share::DataId);
        response.set_data(payload);
        sendMessage(user, response);
    };
    try {
        const auto mode = request.at("mode").get<std::string>();
        if (mode == "stop") { screenShareLeave(session); return; }
        if (mode != "publish" && mode != "watch") return;
        const auto endpoint = screenShareEndpoint();
        if (!endpoint) {
            reply({{"type", "error"}, {"error", "Screen sharing is disabled or its server media endpoint is invalid."}});
            return;
        }
        auto canPublish = [this](ServerUser *candidate, unsigned room) {
            return candidate && candidate->sState == ServerUser::Authenticated && candidate->cChannel &&
                   candidate->cChannel->iId == room && !candidate->bMute && !candidate->bSuppress &&
                   hasPermission(candidate, candidate->cChannel, ChanACL::Speak);
        };
        auto recheck = [this, canPublish] {
            screenShareRelay->prune();
            if (const auto *active = screenShareRelay->broadcast()) {
                if (!canPublish(qhUsers.value(active->publisher), active->channel)) screenShareLeave(active->publisher);
            }
        };
        if (!screenShareRelay) screenShareRelay = std::make_shared<screen_share::Relay>();
        recheck();
        unsigned int publisher = session;
        if (mode == "publish" && !canPublish(user, channel)) {
            reply({{"type", "error"}, {"error", "You need permission to speak in this channel to share your screen."}});
            return;
        }
        if (mode == "watch") {
            const auto &value = request.at("publisher");
            if (!value.is_number_unsigned() || value.get<uint64_t>() > (std::numeric_limits<unsigned int>::max)()) return;
            publisher = value.get<unsigned int>();
        }
        const auto &sdp = request.at("sdp").get_ref<const std::string &>();
        auto pending = screenShareRelay->offer(session, channel, publisher, mode == "publish", sdp, *endpoint);
        if (mode == "publish") {
            auto *timer = new QTimer(user);
            timer->setTimerType(Qt::PreciseTimer);
            connect(timer, &QTimer::timeout, timer, [timer, current = std::weak_ptr<screen_share::Member>(pending), recheck] {
                const auto source = current.lock();
                if (source && source->active) recheck();
                if (!source || !source->active) {
                    timer->stop();
                    timer->deleteLater();
                }
            });
            timer->start(1000);
        }
        waitForScreenShareAnswer(user, pending, 160, reply, [this, session] { screenShareLeave(session); });
    } catch (const std::exception &) {
        reply({{"type", "error"}, {"error", "The server refused this share. Check the channel, viewer count and media port."}});
    }
}
