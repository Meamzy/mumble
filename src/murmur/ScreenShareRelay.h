#pragma once

#include <rtc/rtc.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace screen_share {
using Json = nlohmann::json;
constexpr auto DataId = "org.mumble.screenshare.relay.v1";
constexpr std::size_t MaxSignal = 24576;
constexpr rtc::SSRC VideoSsrc = 42;
constexpr rtc::SSRC AudioSsrc = 43;
constexpr std::size_t MaxViewers = 8;
constexpr auto MinKeyframeInterval = std::chrono::milliseconds(250);
using Clock = std::chrono::steady_clock;

struct MediaTrack {
    std::shared_ptr<rtc::Track> track;
    int payload = -1;
};

struct Member {
    std::shared_ptr<rtc::PeerConnection> connection;
    MediaTrack video, audio;
    std::atomic<bool> active{true};
    std::optional<Clock::time_point> waitingSince{Clock::now()};

    // Sampled on the server thread. Leave room for a transient ICE disconnect.
    bool expired(Clock::time_point now) {
        using State = rtc::PeerConnection::State;
        const auto state = connection->state();
        if (state == State::Failed || state == State::Closed) return true;
        if (state == State::Connected) waitingSince.reset();
        else if (!waitingSince) waitingSince = now;
        return waitingSince && now - *waitingSince >= std::chrono::seconds(45);
    }
};

struct Broadcast {
    unsigned publisher;
    int channel;
    std::shared_ptr<Member> source;
    std::map<unsigned, std::shared_ptr<Member>> viewers;
    using Destinations = std::vector<std::shared_ptr<Member>>;
    std::shared_ptr<const Destinations> destinations{std::make_shared<Destinations>()};
    std::mutex keyframeMutex;
    std::optional<Clock::time_point> lastKeyframeRequest;

    Broadcast(unsigned user, int room, std::shared_ptr<Member> sender)
        : publisher(user), channel(room), source(std::move(sender)) {}

    // Only the server thread changes membership. Media callbacks read a snapshot.
    void updateDestinations() {
        auto current = std::make_shared<Destinations>();
        current->reserve(viewers.size());
        for (const auto &viewer : viewers) current->push_back(viewer.second);
        std::atomic_store(&destinations, std::shared_ptr<const Destinations>(std::move(current)));
    }

    void requestKeyframe(std::chrono::milliseconds minimumInterval) {
        std::lock_guard<std::mutex> lock(keyframeMutex);
        const auto now = Clock::now();
        if (!source->active || !source->video.track->isOpen() ||
            (lastKeyframeRequest && now - *lastKeyframeRequest < minimumInterval)) return;
        try {
            if (source->video.track->requestKeyframe()) lastKeyframeRequest = now;
        } catch (const std::exception &) {} // Publisher closed as the request was sent.
    }

    void forwardClock(const rtc::RtcpSr &report, MediaTrack Member::*kind, rtc::SSRC ssrc) {
        const auto current = std::atomic_load(&destinations);
        if (!source->active || current->empty()) return;
        // Keep the publisher's NTP/RTP mapping for lip sync across the two tracks.
        // Regenerate the compound report with the identifiers advertised to viewers.
        const auto senderSize = rtc::RtcpSr::Size(0);
        const std::string cname = "mumble";
        rtc::binary packet(senderSize + rtc::RtcpSdes::Size({{static_cast<uint8_t>(cname.size())}}));
        auto *sender = reinterpret_cast<rtc::RtcpSr *>(packet.data());
        sender->preparePacket(ssrc, 0);
        sender->setNtpTimestamp(report.ntpTimestamp());
        sender->setRtpTimestamp(report.rtpTimestamp());
        sender->setPacketCount(report.packetCount());
        sender->setOctetCount(report.octetCount());
        auto *description = reinterpret_cast<rtc::RtcpSdes *>(packet.data() + senderSize);
        auto *chunk = description->getChunk(0);
        chunk->setSSRC(ssrc);
        auto *item = chunk->getItem(0);
        item->type = 1; // CNAME
        item->setText(cname);
        description->preparePacket(1);
        for (const auto &viewer : *current) {
            const auto &media = viewer.get()->*kind;
            if (!viewer->active || !media.track || !media.track->isOpen()) continue;
            try { media.track->send(packet.data(), packet.size()); } catch (const std::exception &) {}
        }
    }

    void forward(rtc::binary packet, MediaTrack Member::*kind, rtc::SSRC ssrc) {
        if (!source->active || packet.size() < sizeof(rtc::RtpHeader)) return;
        auto *received = reinterpret_cast<rtc::RtpHeader *>(packet.data());
        if (received->payloadType() != (source.get()->*kind).payload) return;
        const auto current = std::atomic_load(&destinations);
        received->setSsrc(ssrc);
        for (auto it = current->begin(); it != current->end(); ++it) {
            const auto &viewer = *it;
            const auto &media = viewer.get()->*kind;
            if (!viewer->active || !media.track || !media.track->isOpen()) continue;
            received->setPayloadType(static_cast<uint8_t>(media.payload));
            try {
                if (std::next(it) == current->end()) media.track->send(std::move(packet));
                else media.track->send(packet.data(), packet.size());
            } catch (const std::exception &) {} // This viewer closed while forwarding.
        }
    }
};

// Only recent packets can still repair the live decoder. The normal send path
// never waits for repair, including while a viewer asks for a burst of packets.
class ViewerVideoFeedback final : public rtc::MediaHandler {
public:
    explicit ViewerVideoFeedback(std::function<void(std::chrono::milliseconds)> request)
        : keyframe(std::move(request)), pli([this] { keyframe(MinKeyframeInterval); }) {}

    void incoming(rtc::message_vector &messages, const rtc::message_callback &send) override {
        pli.incoming(messages, send);
        unsigned budget = 32;
        bool unrecoverable = false;
        for (const auto &message : messages) {
            if (message->type != rtc::Message::Control) continue;
            for (std::size_t offset = 0; offset + sizeof(rtc::RtcpHeader) <= message->size(); ) {
                const auto *header = reinterpret_cast<const rtc::RtcpHeader *>(message->data() + offset);
                const auto size = header->lengthInBytes();
                if (header->version() != 2 || size > message->size() - offset) break;
                std::size_t bodySize = size;
                if (header->padding()) {
                    const auto padding = std::to_integer<unsigned>((*message)[offset + size - 1]);
                    if (!padding || padding > size - sizeof(rtc::RtcpHeader)) break;
                    bodySize -= padding;
                }
                if (header->payloadType() == 205 && header->reportCount() == 1 &&
                    bodySize >= rtc::RtcpNack::Size(1) && bodySize % 4 == 0) {
                    const auto *nack = reinterpret_cast<const rtc::RtcpNack *>(header);
                    const auto fields = (bodySize - rtc::RtcpNack::Size(0)) / sizeof(rtc::RtcpNackPart);
                    if (nack->header.mediaSourceSSRC() == VideoSsrc && !repairRequested(*nack, fields, budget, send))
                        unrecoverable = true;
                }
                offset += size;
            }
        }
        if (unrecoverable) keyframe(std::chrono::seconds(1));
        messages.clear();
    }

    void outgoing(rtc::message_vector &messages, const rtc::message_callback &) override {
        const auto now = Clock::now();
        for (auto &message : messages) {
            if (rtc::IsRtcp(*message)) {
                message->type = rtc::Message::Control;
                continue;
            }
            if (message->size() < sizeof(rtc::RtpHeader)) continue;
            const auto seq = reinterpret_cast<const rtc::RtpHeader *>(message->data())->seqNumber();
            std::lock_guard<std::mutex> lock(cacheMutex);
            auto &slot = cache[seq % cache.size()];
            // A reordered or duplicate packet cannot displace a newer live slot.
            if (slot.packet && now - slot.stored <= MaxRepairAge &&
                (seq == slot.sequence || static_cast<uint16_t>(seq - slot.sequence) >= 0x8000)) continue;
            slot = {message, now, {}, seq, 0};
        }
    }

private:
    static constexpr auto MaxRepairAge = std::chrono::milliseconds(500);
    struct CachedPacket {
        rtc::message_ptr packet;
        Clock::time_point stored, lastRetry;
        uint16_t sequence = 0;
        unsigned retries = 0;
    };

    bool repairRequested(const rtc::RtcpNack &nack, std::size_t fields, unsigned &budget,
                         const rtc::message_callback &send) {
        bool complete = true;
        for (std::size_t i = 0; i < fields; ++i) {
            auto field = nack.parts[i];
            for (const auto sequence : field.getSequenceNumbers()) {
                if (!budget) return false;
                --budget;
                if (!repair(sequence, send)) complete = false;
            }
        }
        return complete;
    }

    bool repair(uint16_t sequence, const rtc::message_callback &send) {
        rtc::message_ptr packet;
        {
            std::lock_guard<std::mutex> lock(cacheMutex);
            auto &slot = cache[sequence % cache.size()];
            const auto now = Clock::now();
            if (!slot.packet || slot.sequence != sequence || now - slot.stored > MaxRepairAge) return false;
            if (slot.retries && now - slot.lastRetry < std::chrono::milliseconds(20)) return true;
            if (slot.retries >= 2) return false;
            ++slot.retries;
            slot.lastRetry = now;
            packet = slot.packet;
        }
        send(rtc::make_message(packet->size(), packet));
        return true;
    }

    std::function<void(std::chrono::milliseconds)> keyframe;
    rtc::PliHandler pli;
    std::mutex cacheMutex;
    std::array<CachedPacket, 256> cache{};
};

class PublisherSession final : public rtc::RtcpReceivingSession {
public:
    PublisherSession(std::weak_ptr<Broadcast> broadcast, MediaTrack Member::*kind, rtc::SSRC ssrc)
        : target(std::move(broadcast)), kind(kind), ssrc(ssrc) {}

    void incoming(rtc::message_vector &messages, const rtc::message_callback &send) override {
        for (const auto &message : messages) {
            if (message->type == rtc::Message::Binary && message->size() >= sizeof(rtc::RtpHeader)) {
                const auto *rtp = reinterpret_cast<const rtc::RtpHeader *>(message->data());
                if (rtp->version() == 2) publisherSsrc.store(rtp->ssrc(), std::memory_order_relaxed);
            } else if (message->type == rtc::Message::Control) {
                for (std::size_t offset = 0; offset + sizeof(rtc::RtcpHeader) <= message->size(); ) {
                    const auto *header = reinterpret_cast<const rtc::RtcpHeader *>(message->data() + offset);
                    const auto size = header->lengthInBytes();
                    if (header->version() != 2 || size > message->size() - offset) break;
                    if (header->payloadType() == 200 && size >= rtc::RtcpSr::Size(0)) {
                        const auto *sr = reinterpret_cast<const rtc::RtcpSr *>(header);
                        if (sr->senderSSRC() == publisherSsrc.load(std::memory_order_relaxed))
                            if (auto active = target.lock()) active->forwardClock(*sr, kind, ssrc);
                    }
                    offset += size;
                }
            }
        }
        rtc::RtcpReceivingSession::incoming(messages, send);
    }

    bool requestKeyframe(const rtc::message_callback &send) override {
        // Viewer RTCP arrives on another transport thread. Its PLI must address
        // the publisher's video SSRC, independent of concurrent receiver reports.
        const auto source = publisherSsrc.load(std::memory_order_relaxed);
        if (!source) return false;
        auto packet = rtc::make_message(rtc::RtcpPli::Size(), rtc::Message::Control);
        reinterpret_cast<rtc::RtcpPli *>(packet->data())->preparePacket(source);
        send(std::move(packet));
        return true;
    }

private:
    std::weak_ptr<Broadcast> target;
    MediaTrack Member::*kind;
    rtc::SSRC ssrc;
    std::atomic<rtc::SSRC> publisherSsrc{0};
};

inline int codecPayload(const rtc::Description::Media &media, const std::string &codec) {
    for (const int payload : media.payloadTypes()) {
        const auto *map = media.rtpMap(payload);
        if (map && map->format == codec && payload >= 0 && payload <= 127) return payload;
    }
    throw std::runtime_error("Unsupported media codec.");
}

// Control operations run on the Mumble server thread. Only packet forwarding
// and RTCP feedback run on the WebRTC worker threads.
class Relay {
public:
    std::shared_ptr<Member> offer(unsigned user, int channel, unsigned publisher,
                                  bool publish, const std::string &sdp, uint16_t port) {
        prune();
        if (!publish && (!stream || publisher == user || stream->publisher != publisher || stream->channel != channel)) {
            throw std::runtime_error("The publisher is not sharing in your channel.");
        }
        if (publish && stream && stream->publisher != user) {
            throw std::runtime_error("A screen share is already active.");
        }
        if (!publish && stream->viewers.size() >= MaxViewers && !stream->viewers.count(user)) {
            throw std::runtime_error("This share has reached its viewer limit.");
        }
        const rtc::Description remote(sdp, rtc::Description::Type::Offer);
        if (remote.mediaCount() < 1 || remote.mediaCount() > 2) throw std::runtime_error("Unexpected media track count.");
        const rtc::Description::Media *video = nullptr, *audio = nullptr;
        for (int i = 0; i < remote.mediaCount(); ++i) {
            const auto item = remote.media(i);
            const auto *media = std::get_if<const rtc::Description::Media *>(&item);
            if (!media) throw std::runtime_error("Unexpected media offer.");
            if ((*media)->type() == "video" && !video) video = *media;
            else if ((*media)->type() == "audio" && !audio) audio = *media;
            else throw std::runtime_error("Unexpected media offer.");
        }
        if (!video) throw std::runtime_error("Video is required.");
        rtc::Configuration configuration;
        configuration.bindAddress = "127.0.0.1";
        configuration.enableIceUdpMux = true;
        configuration.portRangeBegin = port;
        configuration.portRangeEnd = port;
        configuration.disableAutoNegotiation = true;
        auto member = std::make_shared<Member>();
        member->connection = std::make_shared<rtc::PeerConnection>(configuration);
        const auto direction = publish ? rtc::Description::Direction::RecvOnly : rtc::Description::Direction::SendOnly;
        rtc::Description::Video videoAnswer(video->mid(), direction);
        member->video.payload = codecPayload(*video, "VP8");
        videoAnswer.addVP8Codec(member->video.payload);
        if (!publish) videoAnswer.addSSRC(VideoSsrc, "mumble", "screen-share", "screen");
        member->video.track = member->connection->addTrack(videoAnswer);
        if (audio) {
            const bool available = publish || stream->source->audio.track != nullptr;
            rtc::Description::Audio audioAnswer(audio->mid(), available ? direction : rtc::Description::Direction::Inactive);
            member->audio.payload = codecPayload(*audio, "opus");
            audioAnswer.addOpusCodec(member->audio.payload, "minptime=10;stereo=1;sprop-stereo=1");
            if (!publish && available) audioAnswer.addSSRC(AudioSsrc, "mumble", "screen-share", "audio");
            member->audio.track = member->connection->addTrack(audioAnswer);
        }
        std::shared_ptr<Broadcast> broadcast = stream;
        if (publish) {
            broadcast = std::make_shared<Broadcast>(user, channel, member);
            receive(member->video, broadcast, &Member::video, VideoSsrc);
            if (member->audio.track) receive(member->audio, broadcast, &Member::audio, AudioSsrc);
        } else {
            auto keyframe = [target = std::weak_ptr<Broadcast>(broadcast)](std::chrono::milliseconds interval) {
                if (auto active = target.lock()) active->requestKeyframe(interval);
            };
            member->video.track->onOpen([keyframe] { keyframe(MinKeyframeInterval); });
            member->video.track->setMediaHandler(std::make_shared<ViewerVideoFeedback>(keyframe));
            if (member->audio.track) member->audio.track->onMessage([](rtc::binary) {}, nullptr);
        }
        member->connection->setRemoteDescription(remote);
        member->connection->setLocalDescription(rtc::Description::Type::Answer);
        if (publish) {
            leave(user);
            stream = std::move(broadcast);
        }
        else {
            auto &slot = broadcast->viewers[user];
            auto previous = std::move(slot);
            slot = member;
            broadcast->updateDestinations();
            if (previous) close(previous);
        }
        return member;
    }

    void leave(unsigned user) {
        if (!stream) return;
        if (stream->publisher == user) {
            auto stopped = std::move(stream);
            stopped->source->active = false;
            for (auto &entry : stopped->viewers) close(entry.second);
            close(stopped->source);
            return;
        }
        const auto entry = stream->viewers.find(user);
        if (entry == stream->viewers.end()) return;
        auto viewer = std::move(entry->second);
        stream->viewers.erase(entry);
        stream->updateDestinations();
        close(viewer);
    }

    void prune() {
        if (!stream) return;
        const auto now = Clock::now();
        if (stream->source->expired(now)) {
            leave(stream->publisher);
            return;
        }
        for (auto it = stream->viewers.begin(); it != stream->viewers.end(); ) {
            const auto current = it++;
            if (current->second->expired(now)) leave(current->first);
        }
    }

    ~Relay() { if (stream) leave(stream->publisher); }

private:
    static void receive(const MediaTrack &media, const std::shared_ptr<Broadcast> &broadcast,
                        MediaTrack Member::*kind, rtc::SSRC ssrc) {
        media.track->setMediaHandler(std::make_shared<PublisherSession>(broadcast, kind, ssrc));
        media.track->onMessage([target = std::weak_ptr<Broadcast>(broadcast), kind, ssrc](rtc::binary packet) {
            if (auto active = target.lock()) active->forward(std::move(packet), kind, ssrc);
        }, nullptr);
    }

    static void close(const std::shared_ptr<Member> &member) {
        member->active = false;
        try { member->connection->close(); } catch (const std::exception &) {}
    }
    std::shared_ptr<Broadcast> stream;
};
}
