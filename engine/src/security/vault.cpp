#include "security/vault.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <memory>

#include "storage/db.hpp"

namespace sutra::security {
namespace {

constexpr int kIv = 12, kTag = 16;

struct FreeCtx {
  void operator()(EVP_CIPHER_CTX* c) const { EVP_CIPHER_CTX_free(c); }
};
using Ctx = std::unique_ptr<EVP_CIPHER_CTX, FreeCtx>;

const auto* bytes(std::string_view s) { return reinterpret_cast<const unsigned char*>(s.data()); }
int len(auto&& s) { return static_cast<int>(s.size()); }

}  // namespace

Sealed seal(const MasterKey& key, std::string_view aad, std::string_view plaintext) {
  Sealed s{std::vector<unsigned char>(kIv), std::vector<unsigned char>(plaintext.size()),
           std::vector<unsigned char>(kTag)};
  const Ctx ctx{EVP_CIPHER_CTX_new()};
  int n = 0, m = 0;
  if (!ctx || RAND_bytes(s.iv.data(), kIv) != 1 ||
      EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, key.dek().data(), s.iv.data()) !=
          1 ||
      EVP_EncryptUpdate(ctx.get(), nullptr, &n, bytes(aad), len(aad)) != 1 ||
      EVP_EncryptUpdate(ctx.get(), s.ciphertext.data(), &n, bytes(plaintext), len(plaintext)) !=
          1 ||
      EVP_EncryptFinal_ex(ctx.get(), s.ciphertext.data() + n, &m) != 1 ||
      EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG, kTag, s.tag.data()) != 1)
    throw std::runtime_error("credential encryption failed");
  return s;
}

std::string unseal(const MasterKey& key, std::string_view aad, const Sealed& s) {
  if (s.iv.size() != kIv || s.tag.size() != kTag)
    throw DecryptError("credential is corrupt: bad iv or tag length");
  std::string out(s.ciphertext.size(), '\0');
  auto* o = reinterpret_cast<unsigned char*>(out.data());
  auto tag = s.tag;  // SET_TAG takes a non-const pointer
  const Ctx ctx{EVP_CIPHER_CTX_new()};
  int n = 0, m = 0;
  const bool ok =
      ctx &&
      EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, key.dek().data(), s.iv.data()) ==
          1 &&
      EVP_DecryptUpdate(ctx.get(), nullptr, &n, bytes(aad), len(aad)) == 1 &&
      EVP_DecryptUpdate(ctx.get(), o, &n, s.ciphertext.data(), len(s.ciphertext)) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, kTag, tag.data()) == 1 &&
      EVP_DecryptFinal_ex(ctx.get(), o + n, &m) == 1;
  if (!ok) {
    OPENSSL_cleanse(out.data(), out.size());
    throw DecryptError("credential failed authentication: wrong encryption key or tampered data");
  }
  return out;
}

std::span<const CredentialType> credential_types() {
  // ponytail: a fixed table; integration manifests (#58) can register more.
  static const std::vector<CredentialType> types{
      {"httpBasic", {{"user", false}, {"password", true}}},
      {"httpHeader", {{"name", false}, {"value", true}}},
      {"bearerToken", {{"token", true}}},
      {"githubToken", {{"token", true}}},
      // Service tokens for the nodes/*.json starter pack; each manifest says how to send it.
      {"gitlabToken", {{"token", true}}},
      {"slackToken", {{"token", true}}},
      {"discordWebhook", {{"url", true}}},
      {"telegramBotToken", {{"token", true}}},
      {"linearApiKey", {{"token", true}}},
      {"notionToken", {{"token", true}}},
      {"jiraApiToken", {{"email", false}, {"token", true}}},
      {"stripeSecretKey", {{"token", true}}},
      {"cloudflareToken", {{"token", true}}},
      {"resendApiKey", {{"token", true}}},
      {"openaiApiKey", {{"token", true}}},
      {"anthropicApiKey", {{"token", true}}},
      {"airtableToken", {{"token", true}}},
      {"hubspotToken", {{"token", true}}},
      {"twilioApi", {{"accountSid", false}, {"authToken", true}}},
      {"whatsappToken", {{"token", true}}},
      {"teamsWebhook", {{"url", true}}},
      {"geminiApiKey", {{"token", true}}},
      {"awsS3", {{"accessKeyId", false}, {"secretAccessKey", true}}},
      // #102 starter pack, second batch.
      {"pushoverApi", {{"token", true}}},
      {"gotifyAppToken", {{"token", true}}},
      {"matrixToken", {{"token", true}}},
      {"mattermostWebhook", {{"url", true}}},
      {"homeAssistantToken", {{"token", true}}},
      {"todoistToken", {{"token", true}}},
      {"trelloApi", {{"apiKey", false}, {"token", true}}},
      {"asanaToken", {{"token", true}}},
      {"clickupToken", {{"token", true}}},
      {"supabaseKey", {{"token", true}}},
      {"shopifyToken", {{"token", true}}},
      {"mailchimpApiKey", {{"token", true}}},
      {"zendeskApiToken", {{"email", false}, {"token", true}}},
      {"blueskyAccount", {{"identifier", false}, {"appPassword", true}}},
      // Email sender (#71); security: starttls (default) | tls | none.
      {"smtp",
       {{"host", false},
        {"port", false},
        {"security", false},
        {"user", false},
        {"password", true}}},
      // imapTrigger (#99); security: tls (default) | starttls | none. oauth2Credential, an
      // oauth2 credential's id, signs in with XOAUTH2 (Outlook, Gmail) instead of the password.
      {"imap",
       {{"host", false},
        {"port", false},
        {"security", false},
        {"user", false},
        {"password", true},
        {"oauth2Credential", false}}},
      // mqttTrigger and mqtt (#100); url is mqtt://host[:1883] or mqtts://host[:8883].
      {"mqtt", {{"url", false}, {"clientId", false}, {"user", false}, {"password", true}}},
      // Postgres node; sslMode is libpq's (disable | prefer (default) | require | verify-full).
      {"postgres",
       {{"host", false},
        {"port", false},
        {"database", false},
        {"user", false},
        {"password", true},
        {"sslMode", false}}},
      // MySQL node (MySQL or MariaDB); sslMode as postgres's: disable | prefer | require |
      // verify-full.
      {"mysql",
       {{"host", false},
        {"port", false},
        {"database", false},
        {"user", false},
        {"password", true},
        {"sslMode", false}}},
      {"oauth2",
       {{"clientId", false},
        {"clientSecret", true},
        {"authUrl", false},
        {"tokenUrl", false},
        {"scope", false},
        {"grantType", false},  // authorization_code (default) or client_credentials
        {"accessToken", true},
        {"refreshToken", true},
        {"expiresAt", false}}},  // unix seconds; set by the refresh
      // Connect with Google (#75): the instance's OAuth client, and one account's tokens. The
      // client fields are filled in from googleApp when a token is fetched, never stored here.
      // MCP server (#95), Streamable HTTP: headerValue is sent as-is in headerName (default
      // Authorization); or oauth2Credential, an oauth2 credential's id, for a bearer token.
      {"mcpServer",
       {{"url", false}, {"headerName", false}, {"headerValue", true}, {"oauth2Credential", false}}},
      {"googleApp", {{"clientId", false}, {"clientSecret", true}}},
      {"google",
       {{"email", false},  // the connected account
        {"scope", false},
        {"accessToken", true},
        {"refreshToken", true},
        {"expiresAt", false}}},
  };
  return types;
}

const CredentialType* credential_type(std::string_view type) {
  const auto t = credential_types();
  const auto it = std::ranges::find(t, type, &CredentialType::type);
  return it == t.end() ? nullptr : &*it;
}

nlohmann::json load_credential(storage::Connection& c, const MasterKey& key,
                               const std::string& id) {
  auto s = c.query("SELECT name, type, iv, ciphertext, tag FROM credentials WHERE id = ?");
  s.bind(id);
  if (!s.step()) throw std::runtime_error("credential " + id + " not found");
  const auto vec = [&](int col) {
    const auto b = s.blob(col);
    return std::vector<unsigned char>(b.begin(), b.end());
  };
  const std::string type{s.text(1)};
  // ponytail: decrypted copies (this string, the json) are not wiped; mlock + cleanse if needed.
  auto plain = unseal(key, credential_aad(id, type), {vec(2), vec(3), vec(4)});
  auto data = nlohmann::json::parse(plain);
  OPENSSL_cleanse(plain.data(), plain.size());
  return {{"id", id}, {"name", s.text(0)}, {"type", type}, {"data", std::move(data)}};
}

}  // namespace sutra::security
