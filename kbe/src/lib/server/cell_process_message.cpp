#include "cell_process_message.h"
#include "bounded_stream_reader.h"

#include <algorithm>
#include <array>
#include <openssl/crypto.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

namespace KBEngine::CellRecovery
{
namespace
{
using Signature = std::array<uint8, 32>;

bool sign(const uint8* data, size_t size, const std::string& key, Signature& signature)
{
	unsigned int length = 0;
	return HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), data, size,
		signature.data(), &length) != nullptr && length == signature.size();
}
}

bool validProcessKey(const std::string& key)
{
	return key.size() == 64 && std::all_of(key.begin(), key.end(), [](char c)
	{
		return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
	});
}

uint64 newProcessTicket()
{
	uint64 ticket = 0;
	return RAND_bytes(reinterpret_cast<unsigned char*>(&ticket), sizeof(ticket)) == 1 ? ticket : 0;
}

bool ProcessMessage::sameBinding(const ProcessMessage& other) const
{
	return uid == other.uid && cell == other.cell && process == other.process &&
		request == other.request && identity == other.identity && ip == other.ip && port == other.port;
}

bool ProcessMessage::read(MemoryStream& stream, const std::string& key)
{
	Signature signature;
	const auto length = stream.length();
	BoundedStreamReader reader(stream);
	const auto* data = length == WIRE_BYTES ? stream.data() + stream.rpos() : nullptr;
	uint8 operation = 0;
	const bool valid = !key.empty() && data && sign(data, BODY_BYTES, key, signature) &&
		CRYPTO_memcmp(data + BODY_BYTES, signature.data(), signature.size()) == 0 &&
		reader.read(operation) && reader.read(uid) && reader.read(cell) && reader.read(process) &&
		reader.read(request) && reader.read(probe) && reader.read(ticket) && reader.read(identity.pid) &&
		reader.read(identity.started) && reader.read(identity.pidNamespace) &&
		reader.read(ip) && reader.read(port);
	stream.done();
	command = static_cast<ProcessCommand>(operation);
	return valid && cell && process && request && probe && identity.pid && identity.started && ip && port;
}

bool ProcessMessage::write(MemoryStream& stream, const std::string& key) const
{
	if (key.empty() || stream.length())
		return false;
	stream << static_cast<uint8>(command) << uid << cell << process << request << probe << ticket <<
		identity.pid << identity.started << identity.pidNamespace << ip << port;
	Signature signature;
	if (!sign(stream.data(), BODY_BYTES, key, signature))
		return false;
	stream.append(signature.data(), signature.size());
	return true;
}

}
