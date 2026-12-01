#include "peer_list.h"

#include "protobuf_wire.h"

namespace voiceguard {

namespace {

constexpr uint32_t kPeerListFieldPeer = 1; // CSVCMsg_PeerList.peer
constexpr uint32_t kPeerFieldTheyHearYou = 4;
constexpr uint32_t kPeerFieldYouHearThem = 5;

bool IsHearingFlag(uint32_t field, uint32_t type)
{
	return type == wire::kVarint && (field == kPeerFieldTheyHearYou || field == kPeerFieldYouHearThem);
}

// Walks a serialized CSVCMsg_PeerList and calls onPeer(audible, fieldsWithoutFlags) for every
// peer, where `audible` tells whether either hearing flag was set. Fields of the list other
// than `peer` are copied to `out` unchanged (when `out` is not null).
template <typename OnPeer>
bool ForEachPeer(const uint8_t *data, size_t size, std::string *out, OnPeer onPeer)
{
	wire::Reader list(data, size);
	while (!list.AtEnd())
	{
		const uint8_t *fieldStart = list.Position();
		uint32_t field, type;
		if (!list.ReadTag(field, type))
			return false;

		if (field != kPeerListFieldPeer || type != wire::kLengthDelimited)
		{
			if (!list.Skip(type))
				return false;
			if (out)
				out->append(reinterpret_cast<const char *>(fieldStart), size_t(list.Position() - fieldStart));
			continue;
		}

		const uint8_t *peerData;
		size_t peerSize;
		if (!list.ReadBytes(peerData, peerSize))
			return false;

		std::string silenced;
		bool audible = false;
		wire::Reader peer(peerData, peerSize);
		while (!peer.AtEnd())
		{
			const uint8_t *peerFieldStart = peer.Position();
			uint32_t peerField, peerType;
			if (!peer.ReadTag(peerField, peerType))
				return false;
			if (IsHearingFlag(peerField, peerType))
			{
				uint64_t value;
				if (!peer.ReadVarint(value))
					return false;
				audible = audible || value != 0;
				continue; // re-added below as false
			}
			if (!peer.Skip(peerType))
				return false;
			silenced.append(reinterpret_cast<const char *>(peerFieldStart), size_t(peer.Position() - peerFieldStart));
		}
		onPeer(audible, silenced);
	}
	return true;
}

} // namespace

bool SilencePeerList(const uint8_t *data, size_t size, std::string &out, PeerListStats &stats)
{
	out.clear();
	stats = PeerListStats{};
	return ForEachPeer(data, size, &out, [&](bool audible, std::string &peer) {
		wire::WriteTag(peer, kPeerFieldTheyHearYou, wire::kVarint);
		wire::WriteVarint(peer, 0);
		wire::WriteTag(peer, kPeerFieldYouHearThem, wire::kVarint);
		wire::WriteVarint(peer, 0);

		wire::WriteTag(out, kPeerListFieldPeer, wire::kLengthDelimited);
		wire::WriteVarint(out, peer.size());
		out += peer;

		++stats.peers;
		if (audible)
			++stats.audible;
	});
}

int CountAudiblePeers(const uint8_t *data, size_t size)
{
	int audiblePeers = 0;
	const bool valid = ForEachPeer(data, size, nullptr, [&](bool audible, std::string &) {
		if (audible)
			++audiblePeers;
	});
	return valid ? audiblePeers : -1;
}

} // namespace voiceguard
