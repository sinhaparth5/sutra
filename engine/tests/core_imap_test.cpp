#include <algorithm>
#include <atomic>
#include <cstdint>
#include <format>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <boost/asio.hpp>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>

#include "core/nodes.hpp"

using namespace sutra;
using json = nlohmann::json;
namespace asio = boost::asio;

namespace {

// Just enough IMAP for imap_poll: one connection at a time; mailbox `mail` (uid -> message).
// `drop` hangs up the next connection right after the greeting.
struct FakeImap {
  FakeImap() {
    thread_ = std::jthread{[this] { loop(); }};
  }
  ~FakeImap() {
    stopping_ = true;
    boost::system::error_code ec;
    asio::ip::tcp::socket poke{io_};
    poke.connect(acceptor_.local_endpoint(), ec);
  }
  std::string port() const { return std::to_string(acceptor_.local_endpoint().port()); }
  std::vector<std::string> commands() {
    const std::scoped_lock l{mu};
    return commands_;
  }

  std::mutex mu;
  std::map<std::uint64_t, std::string> mail;
  std::uint64_t validity = 7;
  std::atomic<bool> drop = false;

 private:
  void loop() {
    for (;;) {
      asio::ip::tcp::socket s{io_};
      boost::system::error_code ec;
      acceptor_.accept(s, ec);
      if (ec || stopping_) return;
      asio::write(s, asio::buffer(std::string{"* OK fake ready\r\n"}), ec);
      if (drop.exchange(false)) continue;
      std::string buf;
      while (!ec) {
        const auto n = asio::read_until(s, asio::dynamic_buffer(buf), "\r\n", ec);
        if (ec) break;
        const auto line = buf.substr(0, n - 2);
        buf.erase(0, n);
        const auto sp = line.find(' ');
        const auto tag = line.substr(0, sp), cmd = line.substr(sp + 1);
        std::string out;
        {
          const std::scoped_lock l{mu};
          commands_.push_back(cmd);
          const auto top = mail.empty() ? 0 : mail.rbegin()->first;
          if (cmd.starts_with("CAPABILITY")) {
            out = "* CAPABILITY IMAP4rev1\r\n";
          } else if (cmd.starts_with("SELECT")) {
            out = std::format("* {} EXISTS\r\n* OK [UIDVALIDITY {}]\r\n", mail.size(), validity);
          } else if (cmd.starts_with("STATUS")) {
            out = std::format("* STATUS INBOX (UIDVALIDITY {} UIDNEXT {})\r\n", validity, top + 1);
          } else if (cmd.starts_with("UID SEARCH UID ")) {
            const auto from = std::stoull(cmd.substr(15));
            out = "* SEARCH";
            for (const auto& [uid, _] : mail)
              if (uid >= from) out += " " + std::to_string(uid);
            if (out == "* SEARCH" && top) out += " " + std::to_string(top);  // n:* quirk
            out += "\r\n";
          } else if (cmd.starts_with("UID FETCH ")) {
            const auto uid = std::stoull(cmd.substr(10));
            if (const auto it = mail.find(uid); it != mail.end())
              out = std::format("* 1 FETCH (UID {} BODY[] {{{}}}\r\n{})\r\n", uid,
                                it->second.size(), it->second);
          }
        }
        out += tag + " OK done\r\n";
        asio::write(s, asio::buffer(out), ec);
        if (cmd.starts_with("LOGOUT")) break;
      }
    }
  }

  asio::io_context io_;
  asio::ip::tcp::acceptor acceptor_{io_, {asio::ip::make_address("127.0.0.1"), 0}};
  std::atomic<bool> stopping_ = false;
  std::vector<std::string> commands_;
  std::jthread thread_;
};

const std::string kMultipart =
    "Message-ID: <m2@x>\r\n"
    "From: =?UTF-8?B?QWRh?= <ada@x>\r\n"
    "Subject: =?ISO-8859-1?Q?Caf=E9?= =?UTF-8?Q?_menu?=\r\n"
    "MIME-Version: 1.0\r\n"
    "Content-Type: multipart/mixed;\r\n boundary=\"outer\"\r\n"
    "\r\n"
    "preamble\r\n"
    "--outer\r\n"
    "Content-Type: multipart/alternative; boundary=inner\r\n"
    "\r\n"
    "--inner\r\n"
    "Content-Type: text/plain; charset=utf-8\r\n"
    "Content-Transfer-Encoding: quoted-printable\r\n"
    "\r\n"
    "soft=\r\nbreak =E2=9C=93\r\n"
    "--inner\r\n"
    "Content-Type: text/html\r\n"
    "\r\n"
    "<p>hi</p>\r\n"
    "--inner--\r\n"
    "--outer\r\n"
    "Content-Type: application/pdf; name=\"r.pdf\"\r\n"
    "Content-Disposition: attachment; filename*=UTF-8''r%C3%A9sum%C3%A9.pdf\r\n"
    "Content-Transfer-Encoding: base64\r\n"
    "\r\n"
    "JVBERi0x\r\n"
    "--outer--\r\n";

}  // namespace

TEST_CASE("imap: parse_email reads headers, bodies and attachments", "[imap]") {
  const auto m = parse_email(kMultipart, true);
  CHECK(m["messageId"] == "<m2@x>");
  CHECK(m["from"] == "Ada <ada@x>");
  CHECK(m["subject"] == "Café menu");
  CHECK(m["text"] == "softbreak ✓");
  CHECK(m["html"] == "<p>hi</p>");
  REQUIRE(m["attachments"].size() == 1);
  CHECK(m["attachments"][0] == json{{"fileName", "résumé.pdf"},
                                    {"mimeType", "application/pdf"},
                                    {"size", 6},
                                    {"content", "JVBERi0x"}});
  CHECK_FALSE(parse_email(kMultipart, false)["attachments"][0].contains("content"));

  const auto plain = parse_email("Subject: plain\n\nbody\n", false);
  CHECK(plain["subject"] == "plain");
  CHECK(plain["text"] == "body\n");
}

TEST_CASE("imap: the poll fires once per new message and keeps its cursor", "[imap]") {
  FakeImap srv;
  srv.mail[3] = "Subject: old\r\n\r\nold\r\n";
  Node node;
  const json cred = {{"type", "imap"},
                     {"data",
                      {{"host", "127.0.0.1"},
                       {"port", srv.port()},
                       {"security", "none"},
                       {"user", "u"},
                       {"password", "p"}}}};
  NodeContext ctx{.node = node,
                  .inputs = {},
                  .parameters = json::object(),
                  .execution = {},
                  .upstream = {},
                  .log = {},
                  .emit = {},
                  .respond = {},
                  .credential = [&](const std::string&, std::string_view) { return cred; },
                  .run_workflow = {},
                  .workflow = {},
                  .tables = {}};
  json p = {{"credential", "c1"}};

  // First poll only records where the mailbox is.
  auto [none, cursor] = imap_poll(p, "", ctx, {});
  CHECK(none.empty());
  CHECK(json::parse(cursor) == json{{"uidValidity", "7"}, {"uid", 3}});

  // Nothing new: the n:* quirk returns uid 3, which is not new.
  auto [still, same] = imap_poll(p, cursor, ctx, {});
  CHECK(still.empty());
  CHECK(same == cursor);

  {
    const std::scoped_lock l{srv.mu};
    srv.mail[4] = "Subject: one\r\n\r\nfirst\r\n";
    srv.mail[5] = kMultipart;
  }
  // The cursor is a plain string, as the server keeps it in settings across a restart.
  auto [items, next] = imap_poll(p, cursor, ctx, {});
  REQUIRE(items.size() == 2);
  CHECK(items[0].json["uid"] == 4);
  CHECK(items[0].json["subject"] == "one");
  CHECK(items[0].json["mailbox"] == "INBOX");
  CHECK(items[1].json["attachments"][0]["fileName"] == "résumé.pdf");
  CHECK_FALSE(items[1].json["attachments"][0].contains("content"));
  CHECK(json::parse(next)["uid"] == 5);
  auto cmds = srv.commands();
  CHECK(std::ranges::count(cmds, "UID FETCH 4 BODY.PEEK[]") == 1);  // left unread

  auto [again, _] = imap_poll(p, next, ctx, {});
  CHECK(again.empty());

  SECTION("search, mark as read and attachments are passed on") {
    p["search"] = "UNSEEN FROM \"ada\"";
    p["markAsRead"] = true;
    p["downloadAttachments"] = true;
    auto [got, __] = imap_poll(p, cursor, ctx, {});
    REQUIRE(got.size() == 2);
    CHECK(got[1].json["attachments"][0]["content"] == "JVBERi0x");
    cmds = srv.commands();
    CHECK(std::ranges::count(cmds, "UID SEARCH UID 4:* UNSEEN FROM \"ada\"") == 1);
    CHECK(std::ranges::count(cmds, "UID FETCH 5 BODY[]") == 1);
    p["search"] = "ALL\r\nA1 DELETE INBOX";
    CHECK_THROWS(imap_poll(p, cursor, ctx, {}));
  }

  SECTION("a dropped connection fails the poll; the next one picks up where it was") {
    srv.drop = true;
    CHECK_THROWS(imap_poll(p, cursor, ctx, {}));
    auto [retry, n2] = imap_poll(p, cursor, ctx, {});
    CHECK(retry.size() == 2);
    CHECK(n2 == next);
  }

  SECTION("a new UIDVALIDITY starts again from the top") {
    {
      const std::scoped_lock l{srv.mu};
      srv.validity = 9;
    }
    auto [reset, c2] = imap_poll(p, next, ctx, {});
    CHECK(reset.empty());
    CHECK(json::parse(c2) == json{{"uidValidity", "9"}, {"uid", 5}});
  }
}
