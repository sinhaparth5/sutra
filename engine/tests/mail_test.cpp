#include <catch2/catch_test_macros.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <string>
#include <thread>
#include <vector>

#include "core/nodes.hpp"
#include "server/mail.hpp"

using namespace sutra;
using json = nlohmann::json;

namespace {

// One-connection SMTP server on 127.0.0.1: answers 250 to everything, 550 to a RCPT holding
// "bad", and keeps the envelope recipients and the DATA it got.
struct FakeSmtp {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  int port = 0;
  std::vector<std::string> rcpt;
  std::string data;
  std::jthread t;

  FakeSmtp() {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t n = sizeof a;
    ::bind(fd, reinterpret_cast<sockaddr*>(&a), n);
    ::listen(fd, 1);
    ::getsockname(fd, reinterpret_cast<sockaddr*>(&a), &n);
    port = ntohs(a.sin_port);
    t = std::jthread([this] { serve(); });
  }
  ~FakeSmtp() {
    if (t.joinable()) t.join();
    ::close(fd);
  }

  void serve() {
    const int c = ::accept(fd, nullptr, nullptr);
    const auto say = [c](std::string_view s) { (void)::send(c, s.data(), s.size(), 0); };
    std::string buf;
    char tmp[4096];
    bool in_data = false;
    say("220 fake\r\n");
    for (;;) {
      const auto k = ::recv(c, tmp, sizeof tmp, 0);
      if (k <= 0) break;
      buf.append(tmp, static_cast<std::size_t>(k));
      for (std::size_t e; (e = buf.find(in_data ? "\r\n.\r\n" : "\r\n")) != std::string::npos;) {
        if (in_data) {
          data = buf.substr(0, e + 2);
          buf.erase(0, e + 5);
          in_data = false;
          say("250 queued\r\n");
          continue;
        }
        const auto line = buf.substr(0, e);
        buf.erase(0, e + 2);
        if (line.starts_with("RCPT")) {
          if (line.find("bad") != std::string::npos) {
            say("550 no such user\r\n");
            continue;
          }
          rcpt.push_back(line.substr(line.find('<')));
        }
        if (line == "DATA") {
          in_data = true;
          say("354 go\r\n");
        } else if (line == "QUIT") {
          say("221 bye\r\n");
          ::close(c);
          return;
        } else {
          say("250 ok\r\n");
        }
      }
    }
    ::close(c);
  }
};

Outputs send(const json& params, const json& cred) {
  Node node;
  NodeContext ctx{.node = node,
                  .inputs = {{{.json = json::object(), .binary = {}, .paired = {}}}},
                  .parameters = params,
                  .execution = {},
                  .upstream = {},
                  .log = {},
                  .emit = {},
                  .respond = {},
                  .credential = [&](const std::string&, std::string_view) { return cred; },
                  .run_workflow = {}};
  return send_email(ctx);
}

}  // namespace

TEST_CASE("mail: html plus attachment is multipart/mixed with wrapped base64", "[mail]") {
  const auto m = server::mime({.from = "a@b.c",
                               .to = "x@y.z",
                               .subject = "Héllo",
                               .text = "plain",
                               .bcc = "hidden@y.z",
                               .html = "<b>bold</b>",
                               .attachments = {{.file_name = "a.txt",
                                                .mime_type = "text/plain",
                                                .base64 = std::string(100, 'A')}}});
  CHECK(m.find("Subject: =?UTF-8?B?") != std::string::npos);
  CHECK(m.find("Bcc:") == std::string::npos);  // SMTP must not see it
  CHECK(m.find("Content-Type: multipart/mixed; boundary=") != std::string::npos);
  CHECK(m.find("Content-Type: multipart/alternative; boundary=") != std::string::npos);
  CHECK(m.find("text/html; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\n<b>bold</b>") !=
        std::string::npos);
  CHECK(m.find("filename=\"a.txt\"\r\nContent-Transfer-Encoding: base64\r\n\r\n" +
               std::string(76, 'A') + "\r\n" + std::string(24, 'A') + "\r\n") !=
        std::string::npos);
  CHECK(server::mime({.from = "a@b.c", .to = "x@y.z", .subject = "", .text = "", .bcc = "h@y.z"},
                     true)
            .find("Bcc: h@y.z\r\n") != std::string::npos);
  CHECK_THROWS_AS(server::mime({.from = "a",
                                .to = "b",
                                .subject = "",
                                .text = "",
                                .attachments = {{.file_name = "x", .mime_type = "", .base64 = "not base64!"}}}),
                  std::invalid_argument);
  CHECK(server::addresses("Ann <a@b.c>, d@e.f ,") == std::vector<std::string>{"a@b.c", "d@e.f"});
}

TEST_CASE("sendEmail: one message per item through SMTP; a rejected recipient fails", "[mail]") {
  const auto cred = [](int port) {
    return json{{"type", "smtp"},
                {"data", {{"host", "127.0.0.1"}, {"port", std::to_string(port)}, {"security", "none"}}}};
  };
  {
    FakeSmtp srv;
    const auto out = send({{"credential", "c"},
                           {"from", "Me <me@ex.com>"},
                           {"to", "a@x.com, B <b@x.com>"},
                           {"bcc", "c@x.com"},
                           {"subject", "Hi"},
                           {"text", "body"},
                           {"attachments", {{{"fileName", "f.bin"}, {"content", "AAEC"}}}}},
                          cred(srv.port));
    srv.t.join();
    const auto& r = out.at("main").at(0).json;
    CHECK(r["accepted"] == json{"a@x.com", "b@x.com", "c@x.com"});
    CHECK(r["messageId"].get<std::string>().ends_with("@ex.com>"));
    CHECK(srv.rcpt == std::vector<std::string>{"<a@x.com>", "<b@x.com>", "<c@x.com>"});
    CHECK(srv.data.find("Message-ID: " + r["messageId"].get<std::string>()) != std::string::npos);
    CHECK(srv.data.find("Content-Type: application/octet-stream; name=\"f.bin\"") !=
          std::string::npos);
    CHECK(srv.data.find("Bcc:") == std::string::npos);
  }
  {
    FakeSmtp srv;
    CHECK_THROWS(send({{"credential", "c"}, {"from", "me@ex.com"}, {"to", "bad@x.com"}},
                      cred(srv.port)));
  }
}
