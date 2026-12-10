#pragma once

#include "ScreenShareBudget.h"

#include <rtc/rtc.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <atomic>
#include <chrono>
#include <functional>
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
constexpr std::size_t MaxStreams = 4;
constexpr std::size_t PublisherIngressBytesPerSecond = 1250000;
constexpr std::size_t PublisherIngressPacketsPerSecond = 2500;

struct RelayRefusal : std::runtime_error {
    using std::runtime_error::runtime_error;
};
constexpr auto MinKeyframeInterval = std::chrono::milliseconds(250);

struct MediaEndpoint {
    uint16_t port;
    std::string bindAddress = "127.0.0.1";
    std::string advertiseAddress = "127.0.0.1";

    std::string answerSdp(rtc::Description answer) const {
        auto candidates = answer.extractCandidates();
        for (auto &candidate : candidates) {
            if (candidate.type() != rtc::Candidate::Type::Host ||
                candidate.transportType() != rtc::Candidate::TransportType::Udp ||
                !candidate.resolve(rtc::Candidate::ResolveMode::Simple) ||
                candidate.address() != bindAddress || candidate.port() != port) continue;
            candidate.changeAddress(advertiseAddress, port);
            answer.addCandidate(std::move(candidate));
            answer.endCandidates();
            return std::string(answer);
        }
        throw std::runtime_error("The configured media address or UDP port is unavailable.");
    }
};

struct MediaTrack {
    std::shared_ptr<rtc::Track> track;
    int payload = -1;
};

struct Member {
    std::shared_ptr<rtc::PeerConnection> connection;
    MediaTrack video, audio;
    std::atomic<bool> active{true};
    std::optional<Clock::time_point> waitingSince{Clock::now()};
    MediaEndpoint endpoint;

    explicit Member(MediaEndpoint endpoint) : endpoint(std::move(endpoint)) {}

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

inline bool validControl(const rtc::Message &message) {
    std::size_t offset = 0;
    while (offset + sizeof(rtc::RtcpHeader) <= message.size()) {
        const auto *header = reinterpret_cast<const rtc::RtcpHeader *>(message.data() + offset);
        const auto size = header->lengthInBytes();
        if (header->version() != 2 || size < sizeof(rtc::RtcpHeader) || size > message.size() - offset) return false;
        auto body = size;
        if (header->padding()) {
            const auto padding = std::to_integer<unsigned>(message[offset + size - 1]);
            if (offset + size != message.size() || !padding || padding > size - sizeof(rtc::RtcpHeader))
                return false;
            body -= padding;
        }
        if (header->payloadType() == 200 && body < rtc::RtcpSr::Size(header->reportCount())) return false;
        if (header->payloadType() == 201 && body < rtc::RtcpRr::SizeWithReportBlocks(header->reportCount())) return false;
        offset += size;
    }
    return offset != 0 && offset == message.size();
}

struct Broadcast {
    unsigned channel;
    std::shared_ptr<Member> source;
    RateBudget publisherIngress{PublisherIngressBytesPerSecond, PublisherIngressPacketsPerSecond,
                                std::chrono::milliseconds(500)};
    const std::shared_ptr<RateBudget> ingress;
    const std::shared_ptr<ProcessBudget> process;
    std::map<unsigned, std::shared_ptr<Member>> viewers;
    using Destinations = std::vector<std::shared_ptr<Member>>;
    std::shared_ptr<const Destinations> destinations{std::make_shared<Destinations>()};
    std::mutex keyframeMutex;
    std::optional<Clock::time_point> lastKeyframeRequest;

    Broadcast(unsigned room, std::shared_ptr<Member> sender, std::shared_ptr<RateBudget> input,
              std::shared_ptr<ProcessBudget> shared)
        : channel(room), source(std::move(sender)), ingress(std::move(input)),
          process(std::move(shared)) {}

    bool takeIngress(std::size_t size) {
        const auto cost = size + DatagramOverhead;
        return source->active && size <= MaxMediaPacket && publisherIngress.take(cost) && ingress->take(cost);
    }

    bool takeEgress(std::size_t size, std::size_t copies = 1) const {
        return source->active && size <= MaxMediaPacket && copies && process->egress.take(size + DatagramOverhead, copies);
    }

    bool takeRepair(std::size_t size) const {
        return source->active && size <= MaxMediaPacket && process->repair.take(size + DatagramOverhead) &&
               takeEgress(size);
    }

    static bool canSend(const Member &viewer, MediaTrack Member::*kind) {
        const auto &media = viewer.*kind;
        return viewer.active && media.track && media.payload >= 0 && media.track->isOpen();
    }

    using Recipients = std::array<const Member *, MaxViewers>;
    static std::size_t collectRecipients(const Destinations &current, MediaTrack Member::*kind, Recipients &result) {
        std::size_t count = 0;
        for (const auto &viewer : current) {
            if (canSend(*viewer, kind)) result[count++] = viewer.get();
        }
        return count;
    }

    // Only the server thread changes membership. Media callbacks read a snapshot.
    void updateDestinations() {
        auto current = std::make_shared<Destinations>();
        current->reserve(viewers.size());
        for (const auto &viewer : viewers) current->push_back(viewer.second);
        std::atomic_store(&destinations, std::shared_ptr<const Destinations>(std::move(current)));
    }

    void requestKeyframe(std::chrono::milliseconds minimumInterval) {
        if (!source->active || !source->video.track->isOpen()) return;
        {
            const std::lock_guard<std::mutex> lock(keyframeMutex);
            const auto now = Clock::now();
            if (lastKeyframeRequest && now - *lastKeyframeRequest < minimumInterval) return;
            lastKeyframeRequest = now;
        }
        try {
            if (source->active) source->video.track->requestKeyframe();
        } catch (const std::exception &) {} // Publisher closed as the request was sent.
    }

    void forwardClock(const rtc::RtcpSr &report, MediaTrack Member::*kind, rtc::SSRC ssrc) {
        const auto current = std::atomic_load(&destinations);
        Recipients recipients;
        const auto count = collectRecipients(*current, kind, recipients);
        if (!source->active || !count) return;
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
        if (!takeEgress(packet.size(), count)) return;
        for (std::size_t i = 0; i < count; ++i) {
            const auto *viewer = recipients[i];
            if (!source->active || !canSend(*viewer, kind)) continue;
            try { (viewer->*kind).track->send(packet.data(), packet.size()); } catch (const std::exception &) {}
        }
    }

    void forward(rtc::binary packet, MediaTrack Member::*kind, rtc::SSRC ssrc) {
        // Bound the per-viewer retransmission cache in bytes as well as packets.
        // The WebRTC transports normally keep their media packets below the path MTU.
        if (!source->active || packet.size() < sizeof(rtc::RtpHeader) || packet.size() > MaxMediaPacket) return;
        auto *received = reinterpret_cast<rtc::RtpHeader *>(packet.data());
        if (received->version() != 2 || received->payloadType() != (source.get()->*kind).payload) return;
        const auto current = std::atomic_load(&destinations);
        Recipients recipients;
        const auto count = collectRecipients(*current, kind, recipients);
        // Reserve for all eligible viewers together to avoid favoring the first ones under load.
        if (!takeEgress(packet.size(), count)) return;
        received->setSsrc(ssrc);
        for (std::size_t i = 0; i < count; ++i) {
            const auto *viewer = recipients[i];
            if (!source->active || !canSend(*viewer, kind)) continue;
            const auto &media = viewer->*kind;
            received->setPayloadType(static_cast<uint8_t>(media.payload));
            try {
                if (i + 1 == count) media.track->send(std::move(packet));
                else media.track->send(packet.data(), packet.size());
            } catch (const std::exception &) {} // This viewer closed while forwarding.
        }
    }
};

// Only recent packets can still repair the live decoder. The normal send path
// never waits for repair, including while a viewer asks for a burst of packets.
class ViewerVideoFeedback final : public rtc::MediaHandler {
public:
    ViewerVideoFeedback(std::weak_ptr<Broadcast> broadcast, std::weak_ptr<Member> viewer,
                        std::function<void(std::chrono::milliseconds)> request)
        : target(std::move(broadcast)), destination(std::move(viewer)), keyframe(std::move(request)),
          pli([this] { keyframe(MinKeyframeInterval); }) {}

    void incoming(rtc::message_vector &messages, const rtc::message_callback &send) override {
        const auto active = target.lock();
        const auto viewer = destination.lock();
        if (!active || !active->source->active || !viewer || !viewer->active) {
            messages.clear();
            return;
        }
        messages.erase(std::remove_if(messages.begin(), messages.end(), [this](const auto &message) {
            return message->type != rtc::Message::Control || message->size() < sizeof(rtc::RtcpHeader) ||
                   message->size() > MaxMediaPacket || !feedback.take(message->size() + DatagramOverhead) ||
                   !validControl(*message);
        }), messages.end());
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
        const auto active = target.lock();
        const auto viewer = destination.lock();
        if (!active || !active->source->active || !viewer || !viewer->active) return false;
        rtc::message_ptr packet;
        {
            std::lock_guard<std::mutex> lock(cacheMutex);
            auto &slot = cache[sequence % cache.size()];
            const auto now = Clock::now();
            if (!slot.packet || slot.sequence != sequence || now - slot.stored > MaxRepairAge) return false;
            if (slot.retries && now - slot.lastRetry < std::chrono::milliseconds(20)) return true;
            if (slot.retries >= 2 || !repairs.take(slot.packet->size() + DatagramOverhead) ||
                !active->takeRepair(slot.packet->size())) return false;
            ++slot.retries;
            slot.lastRetry = now;
            packet = slot.packet;
        }
        if (!active->source->active || !viewer->active) return false;
        send(rtc::make_message(packet->size(), packet));
        return true;
    }

    std::weak_ptr<Broadcast> target;
    std::weak_ptr<Member> destination;
    RateBudget feedback{16000, 100, std::chrono::milliseconds(250)};
    RateBudget repairs{64000, 100, std::chrono::milliseconds(500)};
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
        const auto active = target.lock();
        if (!active || !active->source->active) {
            messages.clear();
            return;
        }
        messages.erase(std::remove_if(messages.begin(), messages.end(), [&active](const auto &message) {
            return !active->takeIngress(message->size()) ||
                   (message->type == rtc::Message::Control && !validControl(*message));
        }), messages.end());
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
                            active->forwardClock(*sr, kind, ssrc);
                    }
                    offset += size;
                }
            }
        }
        rtc::RtcpReceivingSession::incoming(messages, [active, &send](rtc::message_ptr message) {
            if (active->takeEgress(message->size())) send(std::move(message));
        });
    }

    bool requestKeyframe(const rtc::message_callback &send) override {
        // Viewer RTCP arrives on another transport thread. Its PLI must address
        // the publisher's video SSRC, independent of concurrent receiver reports.
        const auto source = publisherSsrc.load(std::memory_order_relaxed);
        const auto active = target.lock();
        if (!source || !active || !active->takeEgress(rtc::RtcpPli::Size())) return false;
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

inline int codecPayload(const rtc::Description::Media &media, const std::string &codec, int clockRate) {
    for (const int payload : media.payloadTypes()) {
        const auto *map = media.rtpMap(payload);
        if (map && map->format == codec && map->clockRate == clockRate && payload >= 0 && payload <= 127 &&
            (payload < 64 || payload > 95)) return payload; // RTP/RTCP multiplexing (RFC 5761).
    }
    throw std::runtime_error("Unsupported media codec.");
}

// Control operations run on the Mumble server thread. Only packet forwarding
// and RTCP feedback run on the WebRTC worker threads.
class Relay {
public:
    explicit Relay(std::shared_ptr<ProcessBudget> shared) : process(std::move(shared)) {}

    std::shared_ptr<Member> offer(unsigned user, unsigned channel, unsigned publisher,
                                  bool publish, const std::string &sdp, const MediaEndpoint &endpoint) {
        prune();
        const auto current = streams.find(publish ? user : publisher);
        auto broadcast = current == streams.end() ? nullptr : current->second;
        if (!publish && (!broadcast || publisher == user || broadcast->channel != channel)) {
            throw RelayRefusal("The publisher is not sharing in your channel.");
        }
        if (publish && !broadcast && streams.size() >= MaxStreams) {
            throw RelayRefusal("This server already has four live screen shares.");
        }
        if (!publish && broadcast->viewers.size() >= MaxViewers && !broadcast->viewers.count(user)) {
            throw RelayRefusal("This screen share already has eight viewers.");
        }
        if (sdp.empty() || sdp.size() > MaxSignal) throw std::runtime_error("Unexpected offer size.");
        for (std::size_t i = 0; i < sdp.size(); ++i) {
            const auto c = static_cast<unsigned char>(sdp[i]);
            if (c == '\r' && i + 1 < sdp.size() && sdp[i + 1] == '\n') continue;
            if (c < 32 && c != '\n' && c != '\t') throw std::runtime_error("Invalid SDP character.");
        }
        if (!process->offers.take(0)) throw std::runtime_error("Too many relay negotiations.");
        rtc::Description remote(sdp, rtc::Description::Type::Offer);
        // The browser initiates ICE checks toward the configured relay. Its observed
        // return address is learned by ICE; user-supplied probe destinations and DNS
        // names are never supplied to a transport.
        remote.extractCandidates();
        const auto fingerprint = remote.fingerprint();
        using Algorithm = rtc::CertificateFingerprint::Algorithm;
        if (!fingerprint || (fingerprint->algorithm != Algorithm::Sha256 &&
            fingerprint->algorithm != Algorithm::Sha384 && fingerprint->algorithm != Algorithm::Sha512))
            throw std::runtime_error("A SHA-256 or stronger DTLS fingerprint is required.");
        const auto ufrag = remote.iceUfrag(), password = remote.icePwd();
        if (!ufrag || ufrag->size() < 4 || ufrag->size() > 256 ||
            !password || password->size() < 22 || password->size() > 256)
            throw std::runtime_error("Unexpected ICE credentials.");
        if (remote.mediaCount() < 1 || remote.mediaCount() > 2) throw std::runtime_error("Unexpected media track count.");
        const rtc::Description::Media *video = nullptr, *audio = nullptr;
        const rtc::Description &tracks = remote;
        for (int i = 0; i < remote.mediaCount(); ++i) {
            const auto item = tracks.media(i);
            const auto *media = std::get_if<const rtc::Description::Media *>(&item);
            if (!media || (*media)->protocol() != "UDP/TLS/RTP/SAVPF" || (*media)->mid().empty())
                throw std::runtime_error("Unexpected media offer.");
            if ((*media)->type() == "video" && !video) video = *media;
            else if ((*media)->type() == "audio" && !audio) audio = *media;
            else throw std::runtime_error("Unexpected media offer.");
        }
        if (!video) throw std::runtime_error("Video is required.");
        if (audio && audio->mid() == video->mid()) throw std::runtime_error("Duplicate media identifier.");
        using Direction = rtc::Description::Direction;
        const auto requested = publish ? Direction::SendOnly : Direction::RecvOnly;
        auto accepts = [requested](const rtc::Description::Media &media) {
            return !media.isRemoved() && (media.direction() == requested || media.direction() == Direction::SendRecv ||
                                         media.direction() == Direction::Unknown);
        };
        if (!accepts(*video)) throw std::runtime_error("Incompatible video direction.");
        const auto videoPayload = codecPayload(*video, "VP8", 90000);
        const auto audioPayload = audio ? codecPayload(*audio, "opus", 48000) : -1;
        rtc::Configuration configuration;
        configuration.bindAddress = endpoint.bindAddress;
        configuration.enableIceUdpMux = true;
        configuration.portRangeBegin = endpoint.port;
        configuration.portRangeEnd = endpoint.port;
        configuration.disableAutoNegotiation = true;
        auto member = std::make_shared<Member>(endpoint);
        member->connection = std::make_shared<rtc::PeerConnection>(configuration);
        const auto direction = publish ? rtc::Description::Direction::RecvOnly : rtc::Description::Direction::SendOnly;
        rtc::Description::Video videoAnswer(video->mid(), direction);
        member->video.payload = videoPayload;
        videoAnswer.addVP8Codec(member->video.payload);
        if (!publish) videoAnswer.addSSRC(VideoSsrc, "mumble", "screen-share", "screen");
        member->video.track = member->connection->addTrack(videoAnswer);
        if (audio) {
            const bool available = accepts(*audio) && (publish || broadcast->source->audio.payload >= 0);
            rtc::Description::Audio audioAnswer(audio->mid(), available ? direction : rtc::Description::Direction::Inactive);
            member->audio.payload = available ? audioPayload : -1;
            audioAnswer.addOpusCodec(audioPayload, "minptime=10;stereo=1;sprop-stereo=1");
            if (!publish && available) audioAnswer.addSSRC(AudioSsrc, "mumble", "screen-share", "audio");
            member->audio.track = member->connection->addTrack(audioAnswer);
        }
        if (publish) {
            broadcast = std::make_shared<Broadcast>(channel, member, ingress, process);
            receive(member->video, broadcast, &Member::video, VideoSsrc);
            if (member->audio.payload >= 0) receive(member->audio, broadcast, &Member::audio, AudioSsrc);
        } else {
            auto keyframe = [target = std::weak_ptr<Broadcast>(broadcast)](std::chrono::milliseconds interval) {
                if (auto active = target.lock()) active->requestKeyframe(interval);
            };
            member->video.track->onOpen([keyframe] { keyframe(MinKeyframeInterval); });
            member->video.track->setMediaHandler(std::make_shared<ViewerVideoFeedback>(broadcast, member, keyframe));
            if (member->audio.track) member->audio.track->onMessage([](rtc::binary) {}, nullptr);
        }
        member->connection->setRemoteDescription(remote);
        member->connection->setLocalDescription(rtc::Description::Type::Answer);
        if (publish) {
            auto &slot = streams[user];
            auto previous = std::move(slot);
            slot = std::move(broadcast);
            if (previous) closeBroadcast(*previous);
        } else {
            auto &slot = broadcast->viewers[user];
            auto previous = std::move(slot);
            if (previous) previous->active = false;
            slot = member;
            broadcast->updateDestinations();
            if (previous) close(previous);
        }
        return member;
    }

    void stopPublishing(unsigned publisher, const Member *expected = nullptr) {
        const auto entry = streams.find(publisher);
        if (entry == streams.end() || (expected && entry->second->source.get() != expected)) return;
        auto stopped = std::move(entry->second);
        streams.erase(entry);
        closeBroadcast(*stopped);
    }

    void stopWatching(unsigned user, unsigned publisher, const Member *expected = nullptr) {
        const auto active = streams.find(publisher);
        if (active == streams.end()) return;
        auto &broadcast = *active->second;
        const auto entry = broadcast.viewers.find(user);
        if (entry == broadcast.viewers.end() || (expected && entry->second.get() != expected)) return;
        auto viewer = std::move(entry->second);
        viewer->active = false;
        broadcast.viewers.erase(entry);
        broadcast.updateDestinations();
        close(viewer);
    }

    void leave(unsigned user) {
        stopPublishing(user);
        for (const auto &entry : streams) stopWatching(user, entry.first);
    }

    void prune() {
        const auto now = Clock::now();
        for (auto it = streams.begin(); it != streams.end();) {
            const auto &active = *(it++);
            const auto publisher = active.first;
            auto &broadcast = *active.second;
            if (broadcast.source->expired(now)) {
                stopPublishing(publisher);
                continue;
            }
            for (auto viewer = broadcast.viewers.begin(); viewer != broadcast.viewers.end();) {
                const auto current = viewer++;
                if (current->second->expired(now)) stopWatching(current->first, publisher);
            }
        }
    }

    const auto &broadcasts() const { return streams; }

    ~Relay() { while (!streams.empty()) stopPublishing(streams.begin()->first); }

private:
    static void closeBroadcast(Broadcast &broadcast) {
        broadcast.source->active = false;
        for (auto &entry : broadcast.viewers) entry.second->active = false;
        for (auto &entry : broadcast.viewers) close(entry.second);
        close(broadcast.source);
    }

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
    const std::shared_ptr<ProcessBudget> process;
    const std::shared_ptr<RateBudget> ingress = std::make_shared<RateBudget>(
        MaxStreams * PublisherIngressBytesPerSecond, MaxStreams * PublisherIngressPacketsPerSecond,
        std::chrono::milliseconds(500));
    std::map<unsigned, std::shared_ptr<Broadcast>> streams;
};
}
