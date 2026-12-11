/* This file is part of Metaproxy.
   Copyright (C) Index Data

Metaproxy is free software; you can redistribute it and/or modify it under
the terms of the GNU General Public License as published by the Free
Software Foundation; either version 2, or (at your option) any later
version.

Metaproxy is distributed in the hope that it will be useful, but WITHOUT ANY
WARRANTY; without even the implied warranty of MERCHANTABILITY or
FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
*/

#include "config.hpp"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#include <sys/stat.h>

#include "filter_cgi.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <libxml/parser.h>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

#define DIR "test_filter_cgi_dir"

static void write_script(const char *name, const char *body)
{
    std::string fname = std::string(DIR "/") + name;
    FILE *f = fopen(fname.c_str(), "w");
    if (!f)
    {
        perror(fname.c_str());
        return;
    }
    fputs("#!/bin/sh\n", f);
    fputs(body, f);
    fclose(f);
    chmod(fname.c_str(), 0755);
}

// The CGI programs, made before the tests and removed after them.
struct Scripts {
    Scripts() {
        mkdir(DIR, 0755);
        write_script("hello.sh",
                     "printf 'Content-Type: text/plain\\r\\n"
                     "Content-Length: 5\\r\\n\\r\\nhello'\n");
        // reports whether descriptor 9 of metaproxy is open in it
        write_script("fds.sh",
                     "if (: >&9) 2>/dev/null; then r=open;"
                     " else r=closed; fi\n"
                     "printf 'Content-Type: text/plain\\r\\n"
                     "Content-Length: %d\\r\\n\\r\\n%s' ${#r} \"$r\"\n");
        // answers, then goes on without its output, with a process of
        // its own that ignores SIGTERM, whose pid it saves
        write_script("linger.sh",
                     "printf 'Content-Type: text/plain\\r\\n"
                     "Content-Length: 2\\r\\n\\r\\nok'\n"
                     "exec >&-\n"
                     "(trap '' TERM; exec sleep 30) &\n"
                     "echo $! > linger.pid\n"
                     "wait\n");
        // closes its input, then answers
        write_script("noinput.sh",
                     "exec <&-\n"
                     "sleep 1\n"
                     "printf 'Content-Type: text/plain\\r\\n"
                     "Content-Length: 2\\r\\n\\r\\nok'\n");
    }
    ~Scripts() {
        remove(DIR "/hello.sh");
        remove(DIR "/fds.sh");
        remove(DIR "/linger.sh");
        remove(DIR "/linger.pid");
        remove(DIR "/noinput.sh");
        rmdir(DIR);
    }
};

BOOST_GLOBAL_FIXTURE(Scripts);

// Sends a request for path through the cgi filter; returns the body of
// the response, or "-" if there is no 200 response. With content, the
// request is a POST of it.
static std::string cgi(const char *path, const std::string &content = "")
{
    mp::RouterChain router;
    mp::filter::CGI cgi;
    const char *conf =
        "<filter type=\"cgi\">"
        "<map path=\"/hello\" exec=\"" DIR "/hello.sh\"/>"
        "<map path=\"/fds\" exec=\"" DIR "/fds.sh\"/>"
        "<map path=\"/linger\" exec=\"" DIR "/linger.sh\"/>"
        "<map path=\"/noinput\" exec=\"" DIR "/noinput.sh\"/>"
        "</filter>";
    xmlDocPtr doc = xmlParseMemory(conf, strlen(conf));
    BOOST_REQUIRE(doc);
    cgi.configure(xmlDocGetRootElement(doc), false, 0);
    xmlFreeDoc(doc);
    router.append(cgi);

    mp::odr odr;
    Z_GDU *gdu = z_get_HTTP_Request_host_path(odr, "localhost", path);
    Z_HTTP_Request *hreq = gdu->u.HTTP_Request;
    if (content.length())
    {
        hreq->method = odr_strdup(odr, "POST");
        z_HTTP_header_set(odr, &hreq->headers, "Content-Type",
                          "application/octet-stream");
        hreq->content_buf = (char *) odr_malloc(odr, content.length());
        memcpy(hreq->content_buf, content.c_str(), content.length());
        hreq->content_len = (int) content.length();
    }
    else
        hreq->method = odr_strdup(odr, "GET");
    mp::Package pack;
    pack.request() = gdu;
    pack.router(router).move();
    Z_GDU *res = pack.response().get();
    if (!res || res->which != Z_GDU_HTTP_Response ||
        res->u.HTTP_Response->code != 200)
        return "-";
    Z_HTTP_Response *hres = res->u.HTTP_Response;
    return std::string(hres->content_buf ? hres->content_buf : "",
                       hres->content_len);
}

BOOST_AUTO_TEST_CASE( test_filter_cgi_hello )
{
    BOOST_CHECK_EQUAL(cgi("/hello"), "hello");
}

// The program must not get the descriptors of metaproxy: client
// sockets, or the pipes of other CGI requests, which then would not
// see the end of their output.
BOOST_AUTO_TEST_CASE( test_filter_cgi_no_inherited_fds )
{
    int p[2];
    BOOST_REQUIRE(pipe(p) == 0);
    BOOST_REQUIRE(dup2(p[1], 9) == 9);
    BOOST_CHECK_EQUAL(cgi("/fds"), "closed");
    close(9);
    close(p[0]);
    close(p[1]);
}

// A program that has answered but does not exit must not hold the
// request until it does, and the processes it started must be ended
// with it.
BOOST_AUTO_TEST_CASE( test_filter_cgi_lingering_child )
{
    time_t start = time(0);
    BOOST_CHECK_EQUAL(cgi("/linger"), "ok");
    BOOST_CHECK(time(0) - start < 10);

    FILE *f = fopen(DIR "/linger.pid", "r");
    BOOST_REQUIRE(f);
    int pid = 0;
    BOOST_REQUIRE(fscanf(f, "%d", &pid) == 1);
    fclose(f);
    // gone, once init has reaped it
    int i;
    for (i = 0; i < 50 && kill(pid, 0) == 0; i++)
        usleep(100000);
    BOOST_CHECK_MESSAGE(i < 50, "sleep " << pid << " still runs");
}

// A program may answer without reading what was posted. Writing the
// rest then fails; that must not raise SIGPIPE, which would end a
// process that does not ignore it, and the answer must still come.
BOOST_AUTO_TEST_CASE( test_filter_cgi_input_not_read )
{
    std::string content(1024 * 1024, 'x');
    BOOST_CHECK_EQUAL(cgi("/hello", content), "hello");
    BOOST_CHECK_EQUAL(cgi("/noinput", content), "ok");
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */
