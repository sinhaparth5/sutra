// formTrigger pages (/form, /form-test): server-rendered HTML with no script, so a form works
// without the SPA and stays a few KB. GET shows the form; POST checks it and starts the workflow.
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include <openssl/evp.h>
#include "api_internal.hpp"
#include "server/api.hpp"

namespace sutra::server {

using namespace detail;

namespace {

using json = nlohmann::json;

constexpr int kPostsPerMinute = 10;                // per client IP, all forms together
constexpr std::string_view kHoneypot = "website";  // hidden from people; bots fill it in

std::string esc(std::string_view s) {
  std::string out;
  for (const char c : s) switch (c) {
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '&':
        out += "&amp;";
        break;
      case '"':
        out += "&quot;";
        break;
      case '\'':
        out += "&#39;";
        break;
      default:
        out += c;
    }
  return out;
}

std::string b64(std::string_view s) {
  std::string out(4 * ((s.size() + 2) / 3), '\0');
  EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                  reinterpret_cast<const unsigned char*>(s.data()), static_cast<int>(s.size()));
  return out;
}

// The editor's theme tokens (ui/src/index.css); dark follows the system setting.
constexpr std::string_view kStyle = R"(
:root{--bg:oklch(.962 .006 85);--fg:oklch(.18 .004 85);--card:oklch(1 0 0);--muted:oklch(.5 .008 85);
--border:oklch(.89 .007 85);--primary:oklch(.17 0 0);--on-primary:oklch(.985 0 0);
--danger:oklch(.56 .2 27);--ring:oklch(.55 .01 85);color-scheme:light dark}
@media (prefers-color-scheme:dark){:root{--bg:oklch(.16 .004 85);--fg:oklch(.96 .004 85);
--card:oklch(.2 .004 85);--muted:oklch(.72 .008 85);--border:oklch(1 0 0/15%);
--primary:oklch(.96 .004 85);--on-primary:oklch(.17 0 0);--danger:oklch(.7 .19 22);--ring:oklch(.6 .01 85)}}
*{box-sizing:border-box}body{margin:0;background:var(--bg);color:var(--fg);
font:15px/1.5 system-ui,sans-serif}main{max-width:36rem;margin:3rem auto;padding:2rem;
background:var(--card);border:1px solid var(--border);border-radius:.75rem}
h1{font-size:1.4rem;margin:0 0 .5rem}.desc{color:var(--muted);white-space:pre-line;margin:0 0 1.5rem}
.field{display:flex;flex-direction:column;gap:.35rem;margin-bottom:1.1rem}label{font-weight:500}
.req{color:var(--danger)}input,textarea,select{font:inherit;color:inherit;background:transparent;
border:1px solid var(--border);border-radius:.5rem;padding:.5rem .65rem}
input:focus,textarea:focus,select:focus{outline:2px solid var(--ring);outline-offset:1px}
.check{flex-direction:row;align-items:center;gap:.5rem}.err{color:var(--danger);font-size:.85rem;margin:0}
button{font:inherit;font-weight:500;background:var(--primary);color:var(--on-primary);border:0;
border-radius:.5rem;padding:.6rem 1.2rem;cursor:pointer}.hp{position:absolute;left:-9999px}
.test{font-size:.8rem;color:var(--muted);border:1px dashed var(--border);border-radius:.5rem;
padding:.4rem .6rem;margin:0 0 1rem}
)";

WebhookReply page(unsigned status, std::string_view title, const std::string& inner) {
  return {.status = status,
          .content_type = "text/html; charset=utf-8",
          .headers = {{"cache-control", "no-store"}},
          .body = std::format("<!doctype html><html lang=en><meta charset=utf-8><meta "
                              "name=viewport content=\"width=device-width,initial-scale=1\">"
                              "<title>{}</title><style>{}</style><main>{}</main></html>",
                              esc(title), kStyle, inner)};
}

std::string title_of(const json& p) {
  const auto t = p.value("title", "");
  return t.empty() ? "Form" : t;
}

// values: field index -> what was typed (kept when the form comes back with errors).
WebhookReply render(unsigned status, const json& p, bool test,
                    const std::map<std::size_t, std::string>& values = {},
                    const std::map<std::size_t, std::string>& errors = {}) {
  const auto& fields = p["fields"];
  const bool files =
      std::ranges::any_of(fields, [](const json& f) { return f.value("type", "text") == "file"; });
  std::string h = "<h1>" + esc(title_of(p)) + "</h1>";
  if (const auto d = p.value("description", ""); !d.empty())
    h += "<p class=desc>" + esc(d) + "</p>";
  if (test) h += "<p class=test>Test form: a submission runs the workflow in the editor.</p>";
  h += std::format("<form method=post{}>", files ? " enctype=\"multipart/form-data\"" : "");
  for (std::size_t i = 0; i < fields.size(); ++i) {
    const auto& f = fields[i];
    const auto type = f.value("type", "text"), label = f.value("label", "");
    const auto id = std::format("f{}", i);
    const bool req = f.value("required", false);
    const auto value = values.contains(i) ? esc(values.at(i)) : std::string{};
    const auto ph = esc(f.value("placeholder", ""));
    const auto attrs = std::format(" id={0} name={0}{1}{2}", id, req ? " required" : "",
                                   ph.empty() ? "" : " placeholder=\"" + ph + "\"");
    const auto mark = req ? " <span class=req>*</span>" : "";
    if (type == "checkbox") {
      h += std::format("<div class=\"field check\"><input type=checkbox value=on{}{}>", attrs,
                       values.contains(i) && !values.at(i).empty() ? " checked" : "");
      h += std::format("<label for={}>{}{}</label>", id, esc(label), mark);
    } else {
      h += std::format("<div class=field><label for={}>{}{}</label>", id, esc(label), mark);
      if (type == "textarea") {
        h += std::format("<textarea rows=5{}>{}</textarea>", attrs, value);
      } else if (type == "select") {
        h += std::format("<select{}><option value=\"\">{}</option>", attrs,
                         ph.empty() ? "Choose…" : ph);
        for (const auto& o : f["options"]) {
          const auto v = esc(o.get<std::string>());
          h += std::format("<option{}>{}</option>", v == value ? " selected" : "", v);
        }
        h += "</select>";
      } else {
        h += std::format("<input type={}{}{}{}>", type, attrs, type == "number" ? " step=any" : "",
                         type == "file" ? "" : " value=\"" + value + "\"");
      }
    }
    if (errors.contains(i)) h += "<p class=err>" + esc(errors.at(i)) + "</p>";
    h += "</div>";
  }
  if (p.value("honeypot", true))
    h += std::format(
        "<div class=hp aria-hidden=true><input name={} tabindex=-1 autocomplete=off></div>",
        kHoneypot);
  h += "<button type=submit>Submit</button></form>";
  return page(status, title_of(p), h);
}

// After a submission: the redirect, or the thank-you message.
WebhookReply submitted(const json& p) {
  if (p.value("respondWith", "message") == "redirect")
    return {.status = 303,
            .content_type = "text/plain",
            .headers = {{"location", p.value("redirectUrl", "")}},
            .body = ""};
  return page(200, title_of(p),
              "<h1>" + esc(title_of(p)) + "</h1><p>" +
                  esc(p.value("responseMessage", "Thanks, your response was recorded.")) + "</p>");
}

struct Part {
  std::string value, file_name, mime;
  bool file = false;
};

// `key="value"` in a Content-Disposition, where key is a whole word ("name" never matches
// "filename").
std::optional<std::string> attr(std::string_view h, std::string_view key) {
  for (auto at = h.find(key); at != h.npos; at = h.find(key, at + 1)) {
    if (at > 0 && h[at - 1] != ' ' && h[at - 1] != ';') continue;
    auto rest = h.substr(at + key.size());
    if (!rest.starts_with("=\"")) continue;
    rest.remove_prefix(2);
    return std::string{rest.substr(0, rest.find('"'))};
  }
  return std::nullopt;
}

// multipart/form-data -> name -> part; nullopt when it does not parse.
// ponytail: one part per name (the last wins), no nested multipart/mixed; browsers send neither
// for these forms.
std::optional<std::map<std::string, Part>> multipart(std::string_view body, std::string_view type) {
  auto b = type.find("boundary=");
  if (b == type.npos) return std::nullopt;
  auto boundary = type.substr(b + 9);
  boundary = boundary.substr(0, boundary.find(';'));
  if (boundary.size() > 1 && boundary.front() == '"')
    boundary = boundary.substr(1, boundary.size() - 2);
  if (boundary.empty()) return std::nullopt;
  const auto delim = "--" + std::string{boundary};
  std::map<std::string, Part> out;
  auto pos = body.find(delim);
  if (pos == body.npos) return std::nullopt;
  pos += delim.size();
  while (!body.substr(pos).starts_with("--")) {
    if (!body.substr(pos).starts_with("\r\n")) return std::nullopt;
    pos += 2;
    const auto head_end = body.find("\r\n\r\n", pos);
    if (head_end == body.npos) return std::nullopt;
    const auto next = body.find("\r\n" + delim, head_end + 4);
    if (next == body.npos) return std::nullopt;
    Part part{.value = std::string{body.substr(head_end + 4, next - head_end - 4)},
              .file_name = {},
              .mime = {},
              .file = false};
    std::string name;
    for (auto heads = body.substr(pos, head_end - pos); !heads.empty();) {
      const auto eol = heads.find("\r\n");
      const auto line = heads.substr(0, eol);
      heads = eol == heads.npos ? "" : heads.substr(eol + 2);
      const auto colon = line.find(':');
      if (colon == line.npos) continue;
      std::string key{line.substr(0, colon)};
      std::ranges::transform(key, key.begin(), [](unsigned char c) { return std::tolower(c); });
      auto value = line.substr(colon + 1);
      while (value.starts_with(' ')) value.remove_prefix(1);
      if (key == "content-disposition") {
        name = attr(value, "name").value_or("");
        if (auto f = attr(value, "filename")) {
          part.file = true;
          part.file_name = std::move(*f);
        }
      } else if (key == "content-type") {
        part.mime = value;
      }
    }
    if (!name.empty()) out[name] = std::move(part);
    pos = next + 2 + delim.size();
  }
  return out;
}

bool is_email(std::string_view s) {
  const auto at = s.find('@');
  return at != 0 && at != s.npos && s.find('@', at + 1) == s.npos &&
         s.find_first_of(" \t\r\n") == s.npos && s.find('.', at + 2) != s.npos && !s.ends_with('.');
}

bool is_date(std::string_view s) {  // YYYY-MM-DD, what <input type=date> sends
  return s.size() == 10 && s[4] == '-' && s[7] == '-' &&
         std::ranges::all_of(std::array{0, 1, 2, 3, 5, 6, 8, 9}, [&](int i) {
           return std::isdigit(static_cast<unsigned char>(s[static_cast<std::size_t>(i)]));
         });
}

}  // namespace

void Api::form(const std::string& workflow_id, const WebhookRouter::Match& m, bool test,
               std::string_view method, const json& headers, std::string_view body,
               std::string_view ip, const WebhookDone& done) {
  const auto& p = m.flow->hooks[m.hook].second.form;
  const auto header = [&](const char* name) {
    return headers.contains(name) ? headers[name].get<std::string>() : std::string{};
  };
  if (const auto& a = p.value("basicAuth", json::object()); a.contains("user")) {
    const auto want =
        "Basic " + b64(a["user"].get<std::string>() + ":" + a["password"].get<std::string>());
    if (!same(header("authorization"), want)) {
      auto r = page(401, "Sign in required", "<p>This form needs a user name and password.</p>");
      r.headers["www-authenticate"] = "Basic realm=\"form\", charset=\"UTF-8\"";
      return done(std::move(r));
    }
  }
  if (method != "POST") return done(render(200, p, test));

  {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock{form_mu_};
    // ponytail: in-memory, per process, fixed one-minute windows; capped by dropping idle IPs.
    if (form_posts_.size() > 10000)
      std::erase_if(form_posts_, [&](const auto& kv) {
        return now - kv.second.first > std::chrono::minutes{1};
      });
    auto& [start, n] = form_posts_[std::string{ip}];
    if (now - start > std::chrono::minutes{1}) start = now, n = 0;
    if (++n > kPostsPerMinute) {
      auto r = page(429, "Too many submissions",
                    "<p>Too many submissions from your address. Try again in a minute.</p>");
      r.headers["retry-after"] = "60";
      return done(std::move(r));
    }
  }

  std::map<std::string, Part> parts;
  const auto type = header("content-type");
  if (type.starts_with("multipart/form-data")) {
    auto mp = multipart(body, type);
    if (!mp) return done(page(400, "Bad request", "<p>The form data did not parse.</p>"));
    parts = std::move(*mp);
  } else {
    const auto fields = url_form(body);
    for (const auto& [k, v] : fields.items())
      parts[k] = {.value = v.get<std::string>(), .file_name = {}, .mime = {}, .file = false};
  }
  if (p.value("honeypot", true) && parts.contains(std::string{kHoneypot}) &&
      !parts[std::string{kHoneypot}].value.empty())
    return done(submitted(p));  // looks accepted, so the bot moves on; nothing runs

  const auto max_mb = p.value("maxFileSizeMb", 5.0);
  const auto& fields = p["fields"];
  json item = json::object();
  std::map<std::size_t, std::string> values, errors;
  for (std::size_t i = 0; i < fields.size(); ++i) {
    const auto& f = fields[i];
    const auto type_i = f.value("type", "text"), label = f.value("label", "");
    const auto key = f.value("name", label);
    const bool req = f.value("required", false);
    const auto it = parts.find(std::format("f{}", i));
    const Part* got = it == parts.end() ? nullptr : &it->second;
    if (type_i == "file") {
      item[key] = nullptr;
      if (!got || got->file_name.empty()) {
        if (req) errors[i] = "Choose a file.";
      } else if (static_cast<double>(got->value.size()) > max_mb * 1024 * 1024) {
        errors[i] = std::format("The file is larger than {} MB.", max_mb);
      } else {
        // ponytail: base64 in the item JSON, like the webhook's body; a BinaryRef once the binary
        // store lands (one per item today, so a form with two files would need it anyway).
        item[key] = {{"fileName", got->file_name},
                     {"mimeType", got->mime.empty() ? "application/octet-stream" : got->mime},
                     {"size", got->value.size()},
                     {"data", b64(got->value)}};
      }
      continue;
    }
    const auto v = got ? got->value : std::string{};
    values[i] = v;
    if (type_i == "checkbox") {
      item[key] = !v.empty();
      if (req && v.empty()) errors[i] = "This box must be ticked.";
      continue;
    }
    if (v.find_first_not_of(" \t\r\n") == v.npos) {
      item[key] = type_i == "number" ? json(nullptr) : json("");
      if (req) errors[i] = "This field is required.";
      continue;
    }
    item[key] = v;
    if (type_i == "email" && !is_email(v)) {
      errors[i] = "Enter an email address.";
    } else if (type_i == "date" && !is_date(v)) {
      errors[i] = "Enter a date (YYYY-MM-DD).";
    } else if (type_i == "select" &&
               std::ranges::find(f["options"], json(v)) == f["options"].end()) {
      errors[i] = "Choose one of the options.";
    } else if (type_i == "number") {
      double d = 0;
      const auto [ptr, ec] = std::from_chars(v.data(), v.data() + v.size(), d);
      if (ec != std::errc{} || ptr != v.data() + v.size() || !std::isfinite(d))
        errors[i] = "Enter a number.";
      else if (std::trunc(d) == d && std::abs(d) < 9e15)
        item[key] = static_cast<std::int64_t>(d);
      else
        item[key] = d;
    }
  }
  if (!errors.empty()) return done(render(400, p, test, values, errors));

  // Invalid UTF-8 typed into a field becomes U+FFFD rather than failing the dump later.
  item = json::parse(item.dump(-1, ' ', false, json::error_handler_t::replace));
  const auto failed = [] {
    return page(500, "Something went wrong",
                "<p>Your answers were received, but processing them failed.</p>");
  };
  try {
    if (!fire(
            workflow_id, m, test, Item{.json = std::move(item), .binary = {}, .paired = {}}, done,
            [&](const std::string&) { return submitted(p); },
            [p, failed](const ExecutionResult& r) {
              return r.status == "SUCCESS" ? submitted(p) : failed();
            }))
      return done(page(503, "Busy", "<p>The server is busy. Try again in a moment.</p>"));
  } catch (const std::exception& e) {
    log::error("form {}: {}", workflow_id, e.what());
    done(failed());
  }
}

}  // namespace sutra::server
