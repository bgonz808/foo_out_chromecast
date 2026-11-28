#include "tls_client.h"

// SCH_CREDENTIALS (the current credential structure, required for TLS 1.3) is only
// declared with SCHANNEL_USE_BLACKLISTS, which in turn needs UNICODE_STRING.
// NOLINTBEGIN(cppcoreguidelines-macro-usage): feature switches read by the SDK headers.
#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS
// NOLINTEND(cppcoreguidelines-macro-usage)
#include <Windows.h>

#include <winternl.h>

#include <schannel.h>
#include <security.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <iterator>
#include <utility>

namespace foc {
namespace {

constexpr unsigned long kContextRequirements =
    ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY | ISC_REQ_ALLOCATE_MEMORY |
    ISC_REQ_STREAM | ISC_REQ_MANUAL_CRED_VALIDATION | ISC_REQ_USE_SUPPLIED_CREDS;

// Upper bound on undecrypted input we are willing to hold. A TLS record is at most
// ~16 KiB plus overhead; anything far beyond that means a broken or hostile peer.
constexpr std::size_t kMaxPendingInput = std::size_t{256} * 1024;

// A handshake flight never needs more rounds than this without new input.
constexpr int kMaxHandshakeRounds = 16;

SecBuffer make_buffer(unsigned long type, std::span<std::byte> bytes) noexcept {
  SecBuffer buffer{};
  buffer.BufferType = type;
  buffer.cbBuffer = static_cast<unsigned long>(bytes.size());
  buffer.pvBuffer = bytes.empty() ? nullptr : bytes.data();
  return buffer;
}

SecBuffer empty_buffer() noexcept {
  SecBuffer buffer{};
  buffer.BufferType = SECBUFFER_EMPTY;
  return buffer;
}

template <std::size_t Count>
SecBufferDesc describe(std::array<SecBuffer, Count>& buffers) noexcept {
  SecBufferDesc description{};
  description.ulVersion = SECBUFFER_VERSION;
  description.cBuffers = static_cast<unsigned long>(Count);
  description.pBuffers = buffers.data();
  return description;
}

// Views the bytes Schannel reports in a SecBuffer.
std::span<const std::byte> view(const SecBuffer& buffer) noexcept {
  if (buffer.pvBuffer == nullptr || buffer.cbBuffer == 0) {
    return {};
  }
  return {static_cast<const std::byte*>(buffer.pvBuffer), buffer.cbBuffer};
}

template <std::size_t Count>
const SecBuffer* find_buffer(const std::array<SecBuffer, Count>& buffers, unsigned long type) noexcept {
  const auto found = std::ranges::find_if(
      buffers, [type](const SecBuffer& buffer) { return buffer.BufferType == type && buffer.cbBuffer > 0; });
  return found != buffers.end() ? &*found : nullptr;
}

}  // namespace

struct TlsClient::Impl {
  CredHandle credentials{};
  bool have_credentials = false;
  CtxtHandle context{};
  bool have_context = false;
  SecPkgContext_StreamSizes sizes{};
  std::wstring server_name;
  // Ciphertext received but not yet consumed by Schannel. Decryption happens in
  // place, so this buffer is mutable scratch space as well.
  std::vector<std::byte> incoming;
  State state = State::Idle;
  std::string error;

  Impl() = default;
  ~Impl() {
    if (have_context) {
      DeleteSecurityContext(&context);
    }
    if (have_credentials) {
      FreeCredentialsHandle(&credentials);
    }
  }
  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;
  Impl(Impl&&) = delete;
  Impl& operator=(Impl&&) = delete;

  bool fail(std::string_view what, SECURITY_STATUS status) {
    state = State::Failed;
    error = std::format("{} (SSPI status 0x{:08X})", what, static_cast<unsigned long>(status));
    return false;
  }

  // Keeps only the trailing `count` bytes of `incoming` (what Schannel reports as
  // SECBUFFER_EXTRA: input belonging to the next message).
  void keep_tail(std::size_t count) {
    if (count >= incoming.size()) {
      return;
    }
    incoming.erase(incoming.begin(), std::prev(incoming.end(), static_cast<std::ptrdiff_t>(count)));
  }

  bool acquire_credentials() {
    SCH_CREDENTIALS config{};
    config.dwVersion = SCH_CREDENTIALS_VERSION;
    config.dwFlags = SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS | SCH_USE_STRONG_CRYPTO;
    // UNISP_NAME_W is a string literal the API declares as non-const.
    std::wstring package = UNISP_NAME_W;
    const SECURITY_STATUS status =
        AcquireCredentialsHandleW(nullptr, package.data(), SECPKG_CRED_OUTBOUND, nullptr, &config, nullptr,
                                  nullptr, &credentials, nullptr);
    if (status != SEC_E_OK) {
      return fail("cannot acquire TLS credentials", status);
    }
    have_credentials = true;
    return true;
  }

  // One InitializeSecurityContext round. Sets `done` when no further round can make
  // progress without more input from the peer.
  bool handshake_round(std::vector<std::byte>& net_out, bool& done) {
    std::array<SecBuffer, 2> in_buffers{make_buffer(SECBUFFER_TOKEN, incoming), empty_buffer()};
    SecBufferDesc in_description = describe(in_buffers);
    std::array<SecBuffer, 1> out_buffers{make_buffer(SECBUFFER_TOKEN, {})};
    SecBufferDesc out_description = describe(out_buffers);
    unsigned long attributes = 0;

    const SECURITY_STATUS status = InitializeSecurityContextW(
        &credentials, have_context ? &context : nullptr, server_name.data(), kContextRequirements, 0, 0,
        have_context ? &in_description : nullptr, 0, &context, &out_description, &attributes, nullptr);

    // Whatever the outcome, a produced token (handshake message or alert) must be sent.
    if (const SecBuffer& token = out_buffers.front(); token.pvBuffer != nullptr) {
      const std::span<const std::byte> bytes = view(token);
      net_out.insert(net_out.end(), bytes.begin(), bytes.end());
      FreeContextBuffer(token.pvBuffer);
    }

    if (status == SEC_E_INCOMPLETE_MESSAGE) {
      done = true;  // need more input; `incoming` is untouched
      return true;
    }
    if (status != SEC_E_OK && status != SEC_I_CONTINUE_NEEDED && status != SEC_I_INCOMPLETE_CREDENTIALS) {
      return fail("TLS handshake failed", status);
    }
    have_context = true;

    if (status == SEC_I_INCOMPLETE_CREDENTIALS) {
      // The server asked for a client certificate; we have none. Calling again with
      // the same input makes Schannel proceed without one.
      return true;
    }

    const SecBuffer& extra = in_buffers[1];
    if (extra.BufferType == SECBUFFER_EXTRA && extra.cbBuffer > 0) {
      keep_tail(extra.cbBuffer);
    } else {
      incoming.clear();
    }

    if (status == SEC_E_OK) {
      const SECURITY_STATUS query = QueryContextAttributesW(&context, SECPKG_ATTR_STREAM_SIZES, &sizes);
      if (query != SEC_E_OK) {
        return fail("cannot query TLS stream sizes", query);
      }
      state = State::Established;
      done = true;
      return true;
    }
    done = incoming.empty();
    return true;
  }

  bool handshake(std::vector<std::byte>& net_out) {
    if (incoming.empty()) {
      return true;  // nothing from the peer to process yet
    }
    bool done = false;
    for (int round = 0; round < kMaxHandshakeRounds && !done; ++round) {
      if (!handshake_round(net_out, done)) {
        return false;
      }
    }
    if (!done) {
      return fail("TLS handshake made no progress", SEC_E_INTERNAL_ERROR);
    }
    return true;
  }

  // Decrypts as many complete records as `incoming` holds.
  bool decrypt(std::vector<std::byte>& net_out, std::vector<std::byte>& plain_out) {
    while (state == State::Established && !incoming.empty()) {
      std::array<SecBuffer, 4> buffers{make_buffer(SECBUFFER_DATA, incoming), empty_buffer(), empty_buffer(),
                                       empty_buffer()};
      SecBufferDesc description = describe(buffers);
      const SECURITY_STATUS status = DecryptMessage(&context, &description, 0, nullptr);
      if (status == SEC_E_INCOMPLETE_MESSAGE) {
        return true;  // wait for the rest of the record
      }
      if (status != SEC_E_OK && status != SEC_I_RENEGOTIATE && status != SEC_I_CONTEXT_EXPIRED) {
        return fail("TLS decryption failed", status);
      }

      if (const SecBuffer* data = find_buffer(buffers, SECBUFFER_DATA);
          data != nullptr && status == SEC_E_OK) {
        const std::span<const std::byte> bytes = view(*data);
        plain_out.insert(plain_out.end(), bytes.begin(), bytes.end());
      }
      // The plaintext was copied out above; only now may `incoming` be rearranged.
      if (const SecBuffer* extra = find_buffer(buffers, SECBUFFER_EXTRA); extra != nullptr) {
        keep_tail(extra->cbBuffer);
      } else {
        incoming.clear();
      }

      if (status == SEC_I_CONTEXT_EXPIRED) {
        state = State::Closed;
        return true;
      }
      if (status == SEC_I_RENEGOTIATE) {
        // TLS 1.3 post-handshake message (e.g. a session ticket) or a TLS 1.2
        // renegotiation: the leftover input goes back through the handshake.
        state = State::Handshaking;
        if (!incoming.empty() && !handshake(net_out)) {
          return false;
        }
      }
    }
    return true;
  }
};

TlsClient::TlsClient() : impl_(std::make_unique<Impl>()) {}
TlsClient::~TlsClient() = default;

void TlsClient::reset() {
  impl_ = std::make_unique<Impl>();
}

TlsClient::State TlsClient::state() const noexcept {
  return impl_->state;
}

const std::string& TlsClient::error() const noexcept {
  return impl_->error;
}

bool TlsClient::start(std::wstring_view server_name, std::vector<std::byte>& net_out) {
  if (impl_->state != State::Idle) {
    return false;
  }
  impl_->server_name = server_name;
  if (!impl_->acquire_credentials()) {
    return false;
  }
  impl_->state = State::Handshaking;
  bool done = false;
  return impl_->handshake_round(net_out, done);
}

bool TlsClient::receive(std::span<const std::byte> net_in, std::vector<std::byte>& net_out,
                        std::vector<std::byte>& plain_out) {
  if (impl_->state != State::Handshaking && impl_->state != State::Established) {
    return impl_->state == State::Closed;
  }
  if (impl_->incoming.size() + net_in.size() > kMaxPendingInput) {
    return impl_->fail("TLS input buffer overflow", SEC_E_BUFFER_TOO_SMALL);
  }
  impl_->incoming.insert(impl_->incoming.end(), net_in.begin(), net_in.end());

  if (impl_->state == State::Handshaking && !impl_->handshake(net_out)) {
    return false;
  }
  return impl_->decrypt(net_out, plain_out);
}

bool TlsClient::send(std::span<const std::byte> plain, std::vector<std::byte>& net_out) {
  if (impl_->state != State::Established) {
    return false;
  }
  const SecPkgContext_StreamSizes& sizes = impl_->sizes;
  std::vector<std::byte> record;
  while (!plain.empty()) {
    const std::size_t chunk = std::min<std::size_t>(plain.size(), sizes.cbMaximumMessage);
    record.assign(std::size_t{sizes.cbHeader} + chunk + sizes.cbTrailer, std::byte{0});
    const std::span<std::byte> whole(record);
    const std::span<std::byte> body = whole.subspan(sizes.cbHeader, chunk);
    std::ranges::copy(plain.first(chunk), body.begin());

    std::array<SecBuffer, 4> buffers{
        make_buffer(SECBUFFER_STREAM_HEADER, whole.first(sizes.cbHeader)), make_buffer(SECBUFFER_DATA, body),
        make_buffer(SECBUFFER_STREAM_TRAILER, whole.subspan(sizes.cbHeader + chunk)), empty_buffer()};
    SecBufferDesc description = describe(buffers);
    const SECURITY_STATUS status = EncryptMessage(&impl_->context, 0, &description, 0);
    if (status != SEC_E_OK) {
      return impl_->fail("TLS encryption failed", status);
    }
    // The three parts are contiguous in `record`; the trailer may come out shorter
    // than the reserved maximum.
    const std::size_t produced = std::size_t{buffers[0].cbBuffer} + buffers[1].cbBuffer + buffers[2].cbBuffer;
    const std::span<const std::byte> wire =
        std::span<const std::byte>(record).first(std::min(produced, record.size()));
    net_out.insert(net_out.end(), wire.begin(), wire.end());
    plain = plain.subspan(chunk);
  }
  return true;
}

}  // namespace foc
