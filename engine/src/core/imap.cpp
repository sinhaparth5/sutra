// imapTrigger (#99): new mail in any IMAP mailbox, through libcurl's IMAP, and the MIME parser
// that turns a message into an item.
#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/nodes.hpp"

namespace sutra {
namespace {

using json = nlohmann::json;

std::string lower(std::string s) {
  std::ranges::transform(s, s.begin(), [](unsigned char c) { return std::tolower(c); });
  return s;
}
std::string_view trim(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
  return s;
}

// ponytail: UTF-8, ASCII and Latin-1 only; other charsets keep their bytes (invalid UTF-8 is
// replaced when the item is stored). Add iconv if mail in other charsets shows up garbled.
std::string to_utf8(std::string s, const std::string& charset) {
  const auto cs = lower(charset);
  if (cs != "iso-8859-1" && cs != "latin1" && cs != "windows-1252") return s;
  std::string out;
  for (const char ch : s) {
    const auto c = static_cast<unsigned char>(ch);
    if (c < 0x80) {
      out += static_cast<char>(c);
    } else {
      out += static_cast<char>(0xC0 | (c >> 6));
      out += static_cast<char>(0x80 | (c & 0x3F));
    }
  }
  return out;
}

std::string unquote_printable(std::string_view s, bool header) {
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '_' && header) {
      out += ' ';
    } else if (s[i] == '=' && i + 1 < s.size() && (s[i + 1] == '\r' || s[i + 1] == '\n')) {
      i += s[i + 1] == '\r' && i + 2 < s.size() && s[i + 2] == '\n' ? 2u : 1u;  // soft break
    } else if (int v = 0;
               s[i] == '=' && i + 2 < s.size() &&
               std::from_chars(s.data() + i + 1, s.data() + i + 3, v, 16).ptr == s.data() + i + 3) {
      out += static_cast<char>(v);
      i += 2;
    } else {
      out += s[i];
    }
  }
  return out;
}

// RFC 2047 encoded words: =?charset?B|Q?text?=; whitespace between two of them is dropped.
std::string decode_words(std::string_view s) {
  std::string out;
  bool after_word = false;
  while (!s.empty()) {
    const auto at = s.find("=?");
    const auto q1 = at == s.npos ? s.npos : s.find('?', at + 2);
    const auto q2 = q1 == s.npos ? s.npos : s.find('?', q1 + 1);
    const auto end = q2 == s.npos ? s.npos : s.find("?=", q2 + 1);
    if (end == s.npos || q2 != q1 + 2) {
      out += s;
      break;
    }
    if (const auto gap = s.substr(0, at); !(after_word && trim(gap).empty())) out += gap;
    const auto charset = std::string{s.substr(at + 2, q1 - at - 2)};
    const auto text = s.substr(q2 + 1, end - q2 - 1);
    std::string bytes;
    try {
      bytes = std::toupper(static_cast<unsigned char>(s[q1 + 1])) == 'B'
                  ? unbase64(std::string{text})
                  : unquote_printable(text, true);
    } catch (const std::exception&) {
      bytes = text;
    }
    out += to_utf8(std::move(bytes), charset.substr(0, charset.find('*')));
    after_word = true;
    s.remove_prefix(end + 2);
  }
  return out;
}

struct Part {
  std::map<std::string, std::string> headers;  // lowercase name -> unfolded value
  std::string_view body;
};

Part split(std::string_view raw) {
  Part p;
  auto eoh = raw.find("\r\n\r\n");
  auto skip = 4;
  if (const auto lf = raw.find("\n\n"); lf < eoh) eoh = lf, skip = 2;
  p.body = eoh == raw.npos ? std::string_view{} : raw.substr(eoh + static_cast<std::size_t>(skip));
  std::string name;
  for (auto head = raw.substr(0, eoh); !head.empty();) {
    const auto nl = head.find('\n');
    auto line = head.substr(0, nl);
    head = nl == head.npos ? std::string_view{} : head.substr(nl + 1);
    if (line.ends_with('\r')) line.remove_suffix(1);
    if (!line.empty() && (line[0] == ' ' || line[0] == '\t')) {
      if (!name.empty()) p.headers[name] += " " + std::string{trim(line)};
    } else if (const auto c = line.find(':'); c != line.npos) {
      name = lower(std::string{trim(line.substr(0, c))});
      if (p.headers.contains(name)) {
        name.clear();  // keep the first
      } else {
        p.headers[name] = std::string{trim(line.substr(c + 1))};
      }
    }
  }
  return p;
}

// `type/subtype; a=b; c="d"` -> {"": "type/subtype", "a": "b", "c": "d"} (names lowercase).
// ponytail: RFC 2231 continuations (name*0*=) are not joined; only a lone name*= is decoded.
std::map<std::string, std::string> header_params(std::string_view v) {
  std::map<std::string, std::string> out;
  bool first = true;
  while (!v.empty()) {
    std::size_t i = 0;
    bool quoted = false;
    for (; i < v.size() && (quoted || v[i] != ';'); ++i)
      if (v[i] == '"') quoted = !quoted;
    const auto item = trim(v.substr(0, i));
    v = i < v.size() ? v.substr(i + 1) : std::string_view{};
    if (first) {
      out[""] = lower(std::string{item});
      first = false;
      continue;
    }
    const auto eq = item.find('=');
    if (eq == item.npos) continue;
    auto key = lower(std::string{trim(item.substr(0, eq))});
    std::string val{trim(item.substr(eq + 1))};
    if (val.size() >= 2 && val.front() == '"' && val.back() == '"')
      val = val.substr(1, val.size() - 2);
    if (key.ends_with('*')) {  // charset'lang'%XX
      key.pop_back();
      const auto q = val.find('\'');
      const auto q2 = q == val.npos ? val.npos : val.find('\'', q + 1);
      if (q2 != val.npos) {
        std::string dec;
        for (std::size_t k = q2 + 1; k < val.size(); ++k) {
          int c = 0;
          if (val[k] == '%' && k + 2 < val.size() &&
              std::from_chars(val.data() + k + 1, val.data() + k + 3, c, 16).ptr ==
                  val.data() + k + 3) {
            dec += static_cast<char>(c);
            k += 2;
          } else {
            dec += val[k];
          }
        }
        val = to_utf8(std::move(dec), val.substr(0, q));
      }
    }
    out[key] = decode_words(val);
  }
  return out;
}

void walk(std::string_view raw, json& mail, bool content, int depth) {
  const auto p = split(raw);
  const auto h = [&](const char* k) {
    const auto it = p.headers.find(k);
    return it == p.headers.end() ? std::string{} : it->second;
  };
  auto ct = header_params(h("content-type"));
  if (ct[""].empty()) ct[""] = "text/plain";
  const auto& type = ct[""];
  if (type.starts_with("multipart/") && !ct["boundary"].empty() && depth < 20) {
    const auto delim = "--" + ct["boundary"];
    auto rest = p.body;
    for (auto at = rest.find(delim); at != rest.npos; at = rest.find(delim)) {
      rest.remove_prefix(at + delim.size());
      if (rest.starts_with("--")) break;  // closing delimiter
      const auto nl = rest.find('\n');
      if (nl == rest.npos) break;
      rest.remove_prefix(nl + 1);
      auto next = rest.find("\n" + delim);
      if (next == rest.npos) next = rest.size();
      auto part = rest.substr(0, next);
      if (part.ends_with('\r')) part.remove_suffix(1);
      walk(part, mail, content, depth + 1);
      rest.remove_prefix(next);
    }
    return;
  }
  const auto cte = lower(std::string{trim(h("content-transfer-encoding"))});
  std::string data;
  try {
    data = cte == "base64"             ? unbase64(std::string{p.body})
           : cte == "quoted-printable" ? unquote_printable(p.body, false)
                                       : std::string{p.body};
  } catch (const std::exception&) {
    data = p.body;
  }
  auto cd = header_params(h("content-disposition"));
  auto name = !cd["filename"].empty() ? cd["filename"] : ct["name"];
  const bool text = type == "text/plain" || type == "text/html";
  if (text && cd[""] != "attachment" && name.empty()) {
    auto& field = mail[type == "text/plain" ? "text" : "html"];
    if (field.get_ref<const std::string&>().empty())
      field = to_utf8(std::move(data), ct["charset"]);
    return;
  }
  json a = {
      {"fileName", name.empty() ? "attachment" : name}, {"mimeType", type}, {"size", data.size()}};
  if (const auto id = h("content-id"); !id.empty()) a["contentId"] = trim(id);
  if (content) a["content"] = base64(data);
  mail["attachments"].push_back(std::move(a));
}

// One curl handle, so the connection (and the selected mailbox) is reused across commands.
struct Imap {
  explicit Imap(const json& d, const std::string& token, std::stop_token stop) : stop_(stop) {
    const auto host = d.value("host", ""), sec = d.value("security", "tls");
    if (host.empty()) throw std::runtime_error("the imap credential has no host");
    if (sec != "starttls" && sec != "tls" && sec != "none")
      throw std::runtime_error("imap security must be tls, starttls or none");
    auto port = d.value("port", "");
    if (port.empty()) port = sec == "tls" ? "993" : "143";
    base_ = std::format("{}://{}:{}/", sec == "tls" ? "imaps" : "imap", host, port);
    if (!h_) throw std::runtime_error("curl_easy_init failed");
    auto* e = h_.get();
    if (sec == "starttls") curl_easy_setopt(e, CURLOPT_USE_SSL, static_cast<long>(CURLUSESSL_ALL));
    curl_easy_setopt(e, CURLOPT_USERNAME, d.value("user", "").c_str());
    if (!token.empty()) {
      curl_easy_setopt(e, CURLOPT_XOAUTH2_BEARER, token.c_str());
      curl_easy_setopt(e, CURLOPT_LOGIN_OPTIONS, "AUTH=XOAUTH2");
    } else {
      curl_easy_setopt(e, CURLOPT_PASSWORD, d.value("password", "").c_str());
    }
    curl_easy_setopt(e, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(e, CURLOPT_TIMEOUT, 120L);
    curl_easy_setopt(e, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(e, CURLOPT_ERRORBUFFER, err_);
    curl_easy_setopt(e, CURLOPT_WRITEDATA, &out_);
    curl_easy_setopt(
        e, CURLOPT_WRITEFUNCTION, +[](char* b, size_t sz, size_t n, void* p) {
          static_cast<std::string*>(p)->append(b, sz * n);
          return sz * n;
        });
    curl_easy_setopt(e, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(e, CURLOPT_XFERINFODATA, &stop_);
    curl_easy_setopt(
        e, CURLOPT_XFERINFOFUNCTION, +[](void* p, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
          return static_cast<std::stop_token*>(p)->stop_requested() ? 1 : 0;
        });
  }

  // `command` in `mailbox` (selected first; empty: none), returning the untagged responses.
  std::string run(const std::string& mailbox, const std::string& command) {
    auto* e = h_.get();
    std::unique_ptr<char, decltype(&curl_free)> path{
        curl_easy_escape(e, mailbox.data(), static_cast<int>(mailbox.size())), curl_free};
    const auto url = base_ + (path ? path.get() : "");
    curl_easy_setopt(e, CURLOPT_URL, url.c_str());
    curl_easy_setopt(e, CURLOPT_CUSTOMREQUEST, command.c_str());
    out_.clear();
    err_[0] = '\0';
    if (const auto rc = curl_easy_perform(e); rc != CURLE_OK)
      throw std::runtime_error(std::format(
          "imap {}: {}{}", base_, rc == CURLE_LOGIN_DENIED ? "authentication failed: " : "",
          *err_ ? err_ : curl_easy_strerror(rc)));
    return std::move(out_);
  }

 private:
  std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> h_{curl_easy_init(), curl_easy_cleanup};
  std::string base_, out_;
  char err_[CURL_ERROR_SIZE] = {};
  std::stop_token stop_;
};

// The number after `key` in `s` (STATUS ... (UIDVALIDITY 7 UIDNEXT 9)), or 0.
std::uint64_t number_after(std::string_view s, std::string_view key) {
  const auto at = s.find(key);
  std::uint64_t v = 0;
  if (at != s.npos && at + key.size() + 1 < s.size()) {
    const auto from = s.data() + at + key.size() + 1;
    std::from_chars(from, s.data() + s.size(), v);
  }
  return v;
}

std::string quoted(const std::string& s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\') out += '\\';
    out += c;
  }
  return out + '"';
}

}  // namespace

json parse_email(std::string_view raw, bool with_content) {
  const auto p = split(raw);
  const auto h = [&](const char* k) {
    const auto it = p.headers.find(k);
    return it == p.headers.end() ? std::string{} : decode_words(it->second);
  };
  json mail = {{"messageId", h("message-id")},
               {"date", h("date")},
               {"from", h("from")},
               {"to", h("to")},
               {"cc", h("cc")},
               {"replyTo", h("reply-to")},
               {"subject", h("subject")},
               {"text", ""},
               {"html", ""},
               {"attachments", json::array()}};
  walk(raw, mail, with_content, 0);
  return mail;
}

std::pair<Items, std::string> imap_poll(const json& params, const std::string& cursor,
                                        NodeContext& ctx, std::stop_token stop) {
  const auto cred = ctx.credential(params.value("credential", ""), "");
  if (cred.value("type", "") != "imap")
    throw std::runtime_error("imapTrigger needs an imap credential, not " +
                             cred.value("type", std::string{"none"}));
  const auto& d = cred["data"];
  std::string token;
  if (const auto o = d.value("oauth2Credential", ""); !o.empty())
    token = ctx.credential(o, "")["data"].value("accessToken", "");
  const auto mailbox = params.value("mailbox", "INBOX");
  const auto search = params.value("search", "");
  for (const auto& s : {mailbox, search})
    if (s.find_first_of("\r\n") != s.npos)
      throw std::runtime_error("mailbox and search must be one line");

  Imap imap{d, token, stop};
  const auto st = imap.run("", "STATUS " + quoted(mailbox) + " (UIDVALIDITY UIDNEXT)");
  const auto validity = std::to_string(number_after(st, "UIDVALIDITY"));
  const auto next = number_after(st, "UIDNEXT");
  const auto c = cursor.empty() ? json::object() : json::parse(cursor, nullptr, false);
  const auto state = [&](std::uint64_t uid) {
    return json{{"uidValidity", validity}, {"uid", uid}}.dump();
  };
  // First poll, or the mailbox was recreated (its UIDs mean nothing now): from here on.
  if (!c.is_object() || c.value("uidValidity", "") != validity)
    return {{}, state(next ? next - 1 : 0)};

  auto last = c.value("uid", std::uint64_t{0});
  const auto found = imap.run(
      mailbox, std::format("UID SEARCH UID {}:*{}{}", last + 1, search.empty() ? "" : " ", search));
  std::vector<std::uint64_t> uids;
  for (std::size_t at = 0; (at = found.find("* SEARCH", at)) != found.npos;) {
    auto line = std::string_view{found}.substr(at + 8);
    line = line.substr(0, line.find('\n'));
    at += 8 + line.size();
    for (const char* p = line.data(); p < line.data() + line.size(); ++p) {
      std::uint64_t u = 0;
      const auto r = std::from_chars(p, line.data() + line.size(), u);
      if (r.ec == std::errc{}) {
        if (u > last) uids.push_back(u);  // n:* always matches the newest, even below n
        p = r.ptr;
      }
    }
  }
  std::ranges::sort(uids);
  // ponytail: at most 50 messages a poll, the rest wait for the next; raise if a mailbox gets
  // bursts larger than 50 * polls.
  if (uids.size() > 50) uids.resize(50);

  const bool seen = params.value("markAsRead", false);
  const bool files = params.value("downloadAttachments", false);
  Items items;
  for (const auto uid : uids) {
    const auto r =
        imap.run(mailbox, std::format("UID FETCH {} {}", uid, seen ? "BODY[]" : "BODY.PEEK[]"));
    const auto open = r.find('{');
    std::size_t n = 0;
    const auto [end, ec] = open == r.npos
                               ? std::from_chars_result{nullptr, std::errc::invalid_argument}
                               : std::from_chars(r.data() + open + 1, r.data() + r.size(), n);
    if (ec != std::errc{}) continue;                                 // expunged since the search
    const auto body = static_cast<std::size_t>(end - r.data()) + 3;  // "}\r\n"
    Item it;
    it.json = parse_email(std::string_view{r}.substr(std::min(body, r.size()), n), files);
    it.json["uid"] = uid;
    it.json["mailbox"] = mailbox;
    it.json = json::parse(it.json.dump(-1, ' ', false, json::error_handler_t::replace));
    items.push_back(std::move(it));
    last = uid;
  }
  return {std::move(items), state(last)};
}

}  // namespace sutra
