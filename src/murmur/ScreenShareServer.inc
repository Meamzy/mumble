// Included in Messages.cpp, where the authenticated plugin-message handler lives.
#include "ScreenShareRelay.h"
#include <QTimer>

namespace {
void waitForScreenShareAnswer(QObject *owner, std::weak_ptr<screen_share::Member> pending,
                              unsigned remaining, std::function<void(screen_share::Json)> reply,
                              std::function<void()> abort) {
    QTimer::singleShot(50, owner, [owner, pending, remaining, reply, abort] {
        const auto member = pending.lock();
        if (!member || !member->active) return;
        if (member->connection->gatheringState() == rtc::PeerConnection::GatheringState::Complete) {
            const auto answer = member->connection->localDescription();
            if (answer) {
                reply({{"type", "answer"}, {"sdp", std::string(*answer)}});
                return;
            }
        }
        if (remaining > 1) waitForScreenShareAnswer(owner, pending, remaining - 1, reply, abort);
        else {
            reply({{"type", "error"}, {"error", "The server could not prepare its media connection."}});
            abort();
        }
    });
}
}

void Server::screenShareLeave(unsigned int session) {
    if (screenShareRelay) screenShareRelay->leave(session);
}

void Server::screenShareMessage(ServerUser *user, const std::string &data) {
    bool portOk = false;
    const auto port = qEnvironmentVariableIntValue("MUMBLE_SCREEN_SHARE_PORT", &portOk);
    if (!portOk || port < 1024 || port > 65535 || data.size() > screen_share::MaxSignal || !user->cChannel) return;
    const auto request = screen_share::Json::parse(data, nullptr, false);
    if (!request.is_object() || !request.contains("id") || !request["id"].is_string()) return;
    const auto id = request["id"].get<std::string>();
    if (id.size() != 24 || id.find_first_not_of("0123456789abcdef") != std::string::npos) return;
    const auto session = user->uiSession;
    const auto channel = user->cChannel->iId;
    auto reply = [this, user, session, channel, id](screen_share::Json body) {
        if (qhUsers.value(session) != user || !user->cChannel || user->cChannel->iId != channel) return;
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
        if (!screenShareRelay) {
            screenShareRelay = std::make_shared<screen_share::Relay>();
            connect(qtTimeout, &QTimer::timeout, this, [this] { screenShareRelay->prune(); });
        }
        const auto publisher = mode == "publish" ? session : request.at("publisher").get<unsigned int>();
        const auto sdp = request.at("sdp").get<std::string>();
        auto pending = screenShareRelay->offer(session, channel, publisher, mode == "publish", sdp, static_cast<uint16_t>(port));
        waitForScreenShareAnswer(user, pending, 160, reply, [this, session] { screenShareLeave(session); });
    } catch (const std::exception &) {
        reply({{"type", "error"}, {"error", "The server refused this share. Check the channel, viewer count and media port."}});
    }
}
