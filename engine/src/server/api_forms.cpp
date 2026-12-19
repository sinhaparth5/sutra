// formTrigger pages (/form, /form-test): server-rendered HTML with no script, so a form works
// without the SPA and stays a few KB. GET shows the form; POST checks it and starts the workflow.
// chatTrigger pages (/chat, /chat-test): the same styling plus a small inline script that posts
// each message and shows the reply.
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <format>
#include <map>
#include <optional>
#include <ranges>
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
constexpr int kChatsPerMinute = 30;                // per client IP, all chats together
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

// 401 unless the trigger has no basicAuth or the request carries it.
std::optional<WebhookReply> unauthorized(const json& p, const json& headers, std::string_view what);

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

std::optional<WebhookReply> unauthorized(const json& p, const json& headers,
                                         std::string_view what) {
  const auto& a = p.value("basicAuth", json::object());
  if (!a.contains("user")) return std::nullopt;
  const auto want =
      "Basic " + b64(a["user"].get<std::string>() + ":" + a["password"].get<std::string>());
  if (headers.contains("authorization") && same(headers["authorization"].get<std::string>(), want))
    return std::nullopt;
  auto r = page(401, "Sign in required",
                std::format("<p>This {} needs a user name and password.</p>", what));
  r.headers["www-authenticate"] = std::format("Basic realm=\"{}\", charset=\"UTF-8\"", what);
  return r;
}

WebhookReply chat_error(unsigned status, std::string_view code, std::string_view message) {
  return {
      .status = status,
      .content_type = "application/json",
      .headers = {},
      .body = json{{"error", {{"code", code}, {"message", message}, {"details", nullptr}}}}.dump()};
}

// The chat page: the welcome message, then the conversation, kept in localStorage per page with
// a random sessionId the workflow receives (an aiAgent's memory key).
constexpr std::string_view kChatStyle = R"(
html,body{height:100%}main.chat{display:flex;flex-direction:column;height:100%;max-width:44rem;
margin:0 auto;padding:0;border:0;border-radius:0;background:var(--bg)}
header{display:flex;align-items:center;gap:.75rem;padding:.9rem 1rem;border-bottom:1px solid
var(--border)}header h1{font-size:1.05rem;margin:0;flex:1}
#log{flex:1;overflow-y:auto;display:flex;flex-direction:column;gap:.6rem;padding:1rem}
.msg{max-width:85%;padding:.55rem .8rem;border-radius:.9rem;white-space:pre-wrap;
overflow-wrap:anywhere}.bot{align-self:flex-start;background:var(--card);border:1px solid
var(--border)}.me{align-self:flex-end;background:var(--primary);color:var(--on-primary)}
.err{align-self:flex-start;color:var(--danger)}.wait{color:var(--muted)}
form{display:flex;gap:.5rem;padding:.75rem 1rem 1rem}textarea{flex:1;resize:none}
button.ghost{background:transparent;color:var(--muted);border:1px solid var(--border);
padding:.3rem .7rem;font-size:.85rem}.test{margin:.75rem 1rem 0}
)";

constexpr std::string_view kChatScript = R"((()=>{
const k='sutra-chat:'+location.pathname,main=document.querySelector('main'),log=document.getElementById('log'),
f=document.querySelector('form'),m=document.getElementById('m');
const id=()=>[...crypto.getRandomValues(new Uint8Array(16))].map(b=>b.toString(16).padStart(2,'0')).join('');
let s;try{s=JSON.parse(localStorage.getItem(k))}catch{}
const save=()=>{try{localStorage.setItem(k,JSON.stringify(s))}catch{}};
const add=(who,text)=>{const d=document.createElement('div');d.className='msg '+who;d.textContent=text;
log.append(d);log.scrollTop=log.scrollHeight;return d};
const draw=()=>{log.replaceChildren();if(main.dataset.welcome)add('bot',main.dataset.welcome);for(const [w,t] of s.msgs)add(w,t)};
const fresh=()=>{s={id:id(),msgs:[]};save();draw()};
if(!s||typeof s.id!=='string'||!Array.isArray(s.msgs))fresh();else draw();
document.getElementById('new').onclick=()=>{fresh();m.focus()};
m.onkeydown=e=>{if(e.key==='Enter'&&!e.shiftKey){e.preventDefault();f.requestSubmit()}};
f.onsubmit=async e=>{e.preventDefault();const t=m.value.trim();if(!t||f.inert)return;
m.value='';add('me',t);s.msgs.push(['me',t]);save();f.inert=true;const w=add('bot wait','…');let r;
try{const res=await fetch(location.pathname,{method:'POST',headers:{'content-type':'application/json'},
body:JSON.stringify({sessionId:s.id,message:t})});const j=await res.json().catch(()=>({}));
r=res.ok?['bot',String(j.reply??'')]:['err',j.error?.message||'Something went wrong ('+res.status+').']}
catch{r=['err','Could not reach the server.']}
w.remove();add(...r);if(r[0]==='bot'){s.msgs.push(r);s.msgs=s.msgs.slice(-200);save()}f.inert=false;m.focus()}})())";

// <script src=".../chat/<workflow>/<path>?widget">: a corner button that opens the chat page in
// an iframe (which the page's allowedOrigins must permit).
constexpr std::string_view kWidget = R"((()=>{
const u=document.currentScript.src.split('?')[0],b=document.createElement('button'),f=document.createElement('iframe');
const z='z-index:2147483647;position:fixed;right:20px;';
b.type='button';b.textContent='\u{1F4AC}';b.setAttribute('aria-label','Open chat');b.setAttribute('aria-expanded','false');
b.style.cssText=z+'bottom:20px;width:56px;height:56px;border-radius:50%;border:0;background:#222;color:#fff;font-size:24px;cursor:pointer;box-shadow:0 4px 14px rgba(0,0,0,.25)';
f.title='Chat';f.hidden=true;
f.style.cssText=z+'bottom:88px;width:min(380px,calc(100vw - 40px));height:min(560px,calc(100vh - 120px));border:1px solid rgba(0,0,0,.15);border-radius:12px;box-shadow:0 8px 30px rgba(0,0,0,.2);background:#fff';
b.onclick=()=>{if(!f.src)f.src=u;f.hidden=!f.hidden;b.setAttribute('aria-expanded',String(!f.hidden));b.setAttribute('aria-label',f.hidden?'Open chat':'Close chat')};
const go=()=>document.body.append(f,b);document.body?go():addEventListener('DOMContentLoaded',go)})())";

WebhookReply chat_page(const json& p, bool test) {
  auto title = p.value("title", "");
  if (title.empty()) title = "Chat";
  std::string origins = "'self'";
  for (const auto o : p.value("allowedOrigins", "") | std::views::split(' '))
    if (const std::string_view v{o}; !v.empty())
      origins = v == "*" ? "*" : origins + " " + std::string{v};
  return {
      .status = 200,
      .content_type = "text/html; charset=utf-8",
      .headers = {{"cache-control", "no-store"},
                  {"content-security-policy",
                   "default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
                   "connect-src 'self'; frame-ancestors " +
                       origins}},
      .body = std::format(
          "<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport "
          "content=\"width=device-width,initial-scale=1\"><title>{0}</title><style>{1}{2}</style>"
          "<main class=chat data-welcome=\"{3}\"><header><h1>{0}</h1><button id=new type=button "
          "class=ghost>New chat</button></header>{4}<div id=log role=log aria-live=polite></div>"
          "<form><textarea id=m rows=2 aria-label=Message placeholder=\"Type a message\" "
          "maxlength=16000></textarea><button type=submit>Send</button></form></main><script>{5}"
          "</script></html>",
          esc(title), kStyle, kChatStyle, esc(p.value("welcomeMessage", "")),
          test ? "<p class=test>Test chat: each message runs the workflow in the editor.</p>" : "",
          kChatScript)};
}

// The reply when no respondToChat answered: the first item of the node that finished last, its
// text (an aiAgent's answer), output or message, else the item as JSON.
WebhookReply chat_reply(const ExecutionResult& r) {
  if (r.status != "SUCCESS") return chat_error(500, "execution_failed", "The workflow failed.");
  const NodeRun* pick = nullptr;
  for (const auto& [_, n] : r.nodes)
    if (n.status == "SUCCESS" && (!pick || n.finished > pick->finished)) pick = &n;
  json item = json::object();
  if (pick)
    for (const auto& [_, items] : pick->outputs)
      if (!items.empty()) {
        item = items.front().json;
        break;
      }
  json reply = item.dump();
  for (const char* key : {"text", "output", "message"})
    if (item.contains(key) && item[key].is_string()) {
      reply = item[key];
      break;
    }
  return {.status = 200,
          .content_type = "application/json",
          .headers = {},
          .body = json{{"reply", reply}}.dump()};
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

bool Api::over_limit(const std::string& key, int per_minute) {
  const auto now = std::chrono::steady_clock::now();
  std::lock_guard lock{form_mu_};
  // ponytail: in-memory, per process, fixed one-minute windows; capped by dropping idle IPs.
  if (form_posts_.size() > 10000)
    std::erase_if(form_posts_,
                  [&](const auto& kv) { return now - kv.second.first > std::chrono::minutes{1}; });
  auto& [start, n] = form_posts_[key];
  if (now - start > std::chrono::minutes{1}) start = now, n = 0;
  return ++n > per_minute;
}

void Api::chat(const std::string& workflow_id, const WebhookRouter::Match& m, bool test,
               std::string_view method, std::string_view query, const json& headers,
               std::string_view body, std::string_view ip, const WebhookDone& done) {
  const auto& p = m.flow->hooks[m.hook].second.form;
  if (method != "POST" && query == "widget")  // public code, loaded cross-origin without auth
    return done({.status = 200,
                 .content_type = "text/javascript; charset=utf-8",
                 .headers = {{"cache-control", "no-cache"}},
                 .body = std::string{kWidget}});
  if (auto r = unauthorized(p, headers, "chat")) return done(std::move(*r));
  if (method != "POST") return done(chat_page(p, test));

  if (over_limit("chat:" + std::string{ip}, kChatsPerMinute)) {
    auto r = chat_error(429, "rate_limited", "Too many messages. Try again in a minute.");
    r.headers["retry-after"] = "60";
    return done(std::move(r));
  }
  const auto in = json::parse(body, nullptr, false);
  if (!in.is_object() || !in.contains("message") || !in["message"].is_string() ||
      !in.contains("sessionId") || !in["sessionId"].is_string() ||
      in["message"].get_ref<const std::string&>().find_first_not_of(" \t\r\n") ==
          std::string::npos ||
      in["message"].get_ref<const std::string&>().size() > 64 * 1024 ||
      in["sessionId"].get_ref<const std::string&>().size() > 200)
    return done(chat_error(400, "bad_request", "send {\"sessionId\": string, \"message\": text}"));
  try {
    if (!fire(
            workflow_id, m, test,
            Item{.json = {{"sessionId", in["sessionId"]}, {"message", in["message"]}},
                 .binary = {},
                 .paired = {}},
            done, [](const std::string&) { return WebhookReply{}; }, chat_reply))
      return done(chat_error(503, "busy", "The server is busy. Try again in a moment."));
  } catch (const std::exception& e) {
    log::error("chat {}: {}", workflow_id, e.what());
    done(chat_error(500, "internal", "Something went wrong."));
  }
}

void Api::form(const std::string& workflow_id, const WebhookRouter::Match& m, bool test,
               std::string_view method, const json& headers, std::string_view body,
               std::string_view ip, const WebhookDone& done) {
  const auto& p = m.flow->hooks[m.hook].second.form;
  const auto header = [&](const char* name) {
    return headers.contains(name) ? headers[name].get<std::string>() : std::string{};
  };
  if (auto r = unauthorized(p, headers, "form")) return done(std::move(*r));
  if (method != "POST") return done(render(200, p, test));

  if (over_limit(std::string{ip}, kPostsPerMinute)) {
    auto r = page(429, "Too many submissions",
                  "<p>Too many submissions from your address. Try again in a minute.</p>");
    r.headers["retry-after"] = "60";
    return done(std::move(r));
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
