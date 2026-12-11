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
#include <iostream>
#include <stdexcept>

#include <metaproxy/util.hpp>
#include "filter_frontend_net.hpp"

#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <yaz/comstack.h>
#include <yaz/poll.h>
#include <time.h>
#include <boost/thread/thread.hpp>
#include <boost/thread/mutex.hpp>
#include <libxml/parser.h>
#include <string.h>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

class FilterInit : public mp::filter::Base
{
public:
    void process(mp::Package &package) const
    {

        if (package.session().is_closed())
        {
            std::cout << "Got Close.\n";
        }

        Z_GDU *gdu = package.request().get();
        if (gdu && gdu->which == Z_GDU_Z3950)
        {
            std::cout << "Got PDU. Sending init response\n";
            mp::odr odr;
            Z_APDU *apdu = odr.create_initResponse(gdu->u.z3950, 0, 0);
            package.response() = apdu;
        }
        return package.move();
    };
    void configure(const xmlNode *ptr, bool test_only, const char *path){};
};

BOOST_AUTO_TEST_CASE(test_filter_frontend_net_1)
{
    try
    {
        mp::filter::FrontendNet nf;
        nf.configure(0, true, 0);
        BOOST_CHECK(false);
    }
    catch (metaproxy_1::filter::FilterException &e)
    {
        BOOST_CHECK_EQUAL(std::string(e.what()), "FilterException: No ports for Frontend");
    }
}

BOOST_AUTO_TEST_CASE(test_filter_frontend_net_2)
{
    mp::RouterChain router;

    FilterInit tf;

    router.append(tf);

    // Create package with Z39.50 init request in it
    mp::Package pack;

    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_initRequest);

    pack.request() = apdu;
    // Done creating query.

    // Put it in router
    pack.router(router).move();

    // Inspect that we got Z39.50 init response
    yazpp_1::GDU *gdu = &pack.response();

    Z_GDU *z_gdu = gdu->get();
    BOOST_CHECK(z_gdu);
    if (z_gdu)
    {
        BOOST_CHECK_EQUAL(z_gdu->which, Z_GDU_Z3950);
        BOOST_CHECK_EQUAL(z_gdu->u.z3950->which, Z_APDU_initResponse);
    }
}

BOOST_AUTO_TEST_CASE(test_filter_frontend_net_3)
{
    mp::RouterChain router;

    // put in frontend first
    mp::filter::FrontendNet filter_front;

    std::vector<std::string> ports;
#ifdef _WIN32
    // YAZ does not support Unix-domain sockets on Windows.
    ports.insert(ports.begin(), "tcp:127.0.0.1:0");
#else
    ports.insert(ports.begin(), "unix:socket");
#endif
    filter_front.set_ports(ports);
    filter_front.set_listen_duration(1); // listen a short time only
    router.append(filter_front);

    // put in a backend
    FilterInit filter_init;
    router.append(filter_init);

    mp::Package pack;

    pack.router(router).move();
}

// Answers HTTP requests, and Z39.50 searches, after a delay, so that their responses come
// back from the thread pool after later pipelined requests were read,
// and counts the close packages it sees. The body names the path.
class FilterSlowHTTP : public mp::filter::Base
{
public:
    FilterSlowHTTP() : m_closes(0), m_requests(0) {}
    void process(mp::Package &package) const
    {
        if (package.session().is_closed())
        {
            boost::mutex::scoped_lock lock(m_mutex);
            m_closes++;
            return;
        }
        Z_GDU *gdu = package.request().get();
        if (gdu && gdu->which == Z_GDU_HTTP_Request)
        {
            {
                boost::mutex::scoped_lock lock(m_mutex);
                m_requests++;
            }
            boost::this_thread::sleep(boost::posix_time::milliseconds(300));
            mp::odr odr;
            Z_GDU *res = odr.create_HTTP_Response(
                package.session(), gdu->u.HTTP_Request, 200);
            std::string body = std::string("slow ")
                + gdu->u.HTTP_Request->path;
            res->u.HTTP_Response->content_buf = odr_strdup(odr, body.c_str());
            res->u.HTTP_Response->content_len = body.length();
            package.response() = res;
        }
        else if (gdu && gdu->which == Z_GDU_Z3950 &&
                 gdu->u.z3950->which == Z_APDU_searchRequest)
        {
            {
                boost::mutex::scoped_lock lock(m_mutex);
                m_requests++;
            }
            boost::this_thread::sleep(boost::posix_time::milliseconds(300));
            mp::odr odr;
            package.response() =
                odr.create_searchResponse(gdu->u.z3950, 0, 0);
        }
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
    int closes() const
    {
        boost::mutex::scoped_lock lock(m_mutex);
        return m_closes;
    }
    int requests() const
    {
        boost::mutex::scoped_lock lock(m_mutex);
        return m_requests;
    }
private:
    mutable boost::mutex m_mutex;
    mutable int m_closes;
    mutable int m_requests;
};

struct HttpResult
{
    int code;
    std::string body;
};

// One connection: sends the given bytes in one write and collects the
// HTTP responses until it has the expected number, then, if expect_close
// is set, until the server closes. Gives up after 3 seconds. With
// hold_ms it instead closes that long after the write.
struct PipelinedClient
{
    PipelinedClient(const char *addr) : m_addr(addr), m_closed(false) {}
    void run(const char *req, size_t expect, bool expect_close,
             int hold_ms = 0, size_t req_len = 0)
    {
        void *ap;
        COMSTACK cs = cs_create_host(m_addr, 1, &ap);
        if (!cs)
            return;
        if (!req_len)
            req_len = strlen(req);
        if (cs_connect(cs, ap) == 0 &&
            cs_put(cs, const_cast<char *>(req), (int) req_len) == 0)
        {
            if (hold_ms)
            {
                boost::this_thread::sleep(
                    boost::posix_time::milliseconds(hold_ms));
                cs_close(cs);
                return;
            }
            cs_set_blocking(cs, 0);
            char *buf = 0;
            int size = 0;
            time_t end = time(0) + 3;
            while ((m_results.size() < expect || expect_close)
                   && time(0) < end)
            {
                // Data already read into the COMSTACK is not seen by poll
                if (!cs_more(cs))
                {
                    yaz_poll_fd fd;
                    fd.fd = cs_fileno(cs);
                    fd.input_mask = yaz_poll_read;
                    if (yaz_poll(&fd, 1, 1, 0) <= 0)
                        continue;
                }
                int r = cs_get(cs, &buf, &size);
                if (r == 1)
                    continue;
                if (r <= 0)
                {
                    m_closed = true;
                    break;
                }
                ODR odr = odr_createmem(ODR_DECODE);
                Z_GDU *gdu = 0;
                odr_setbuf(odr, buf, r, 0);
                if (z_GDU(odr, &gdu, 0, 0) &&
                    gdu->which == Z_GDU_HTTP_Response)
                {
                    HttpResult h;
                    h.code = gdu->u.HTTP_Response->code;
                    h.body.assign(gdu->u.HTTP_Response->content_buf
                                  ? gdu->u.HTTP_Response->content_buf : "",
                                  gdu->u.HTTP_Response->content_len);
                    m_results.push_back(h);
                }
                else if (gdu && gdu->which == Z_GDU_Z3950)
                {
                    HttpResult h;
                    h.code = -1;  // a Z39.50 response
                    m_results.push_back(h);
                }
                odr_destroy(odr);
            }
            xfree(buf);
        }
        cs_close(cs);
    }
    const char *m_addr;
    std::vector<HttpResult> m_results;
    bool m_closed;
};

// Runs frontend_net with filter_xml in front of FilterSlowHTTP for a few
// seconds while the client function runs in a thread. Returns the
// number of close packages; with requests, stores the number of HTTP
// requests that reached FilterSlowHTTP there.
template<typename F>
static int run_frontend(const char *filter_xml, F client,
                        int *requests = 0)
{
    mp::RouterChain router;
    mp::filter::FrontendNet filter_front;
    xmlDoc *doc = xmlParseMemory(filter_xml, strlen(filter_xml));
    BOOST_REQUIRE(doc);
    filter_front.configure(xmlDocGetRootElement(doc), false, 0);
    xmlFreeDoc(doc);
    filter_front.set_listen_duration(4);
    router.append(filter_front);

    FilterSlowHTTP filter_slow;
    router.append(filter_slow);

    boost::thread thread(client);
    mp::Package pack;
    pack.router(router).move();
    thread.join();
    if (requests)
        *requests = filter_slow.requests();
    return filter_slow.closes();
}

struct OneClient
{
    OneClient(PipelinedClient *c, const char *req, size_t expect,
              bool expect_close, size_t req_len = 0) :
        m_c(c), m_req(req), m_expect(expect), m_expect_close(expect_close),
        m_req_len(req_len) {}
    void operator()()
    {
        boost::this_thread::sleep(boost::posix_time::milliseconds(300));
        m_c->run(m_req, m_expect, m_expect_close, 0, m_req_len);
    }
    PipelinedClient *m_c;
    const char *m_req;
    size_t m_expect;
    bool m_expect_close;
    size_t m_req_len;
};

static bool has(const std::string &s, const char *what)
{
    return s.find(what) != std::string::npos;
}

#ifndef _WIN32
// A stat request pipelined after a request that is still in the thread
// pool must not delete the session that the queued request refers to,
// and its response must follow the earlier one.
BOOST_AUTO_TEST_CASE(test_filter_frontend_net_stat_pipelined)
{
    PipelinedClient c("unix:socket_fn");
    int closes = run_frontend(
        "<filter><port>unix:socket_fn</port>"
        "<stat-req>/stat</stat-req></filter>",
        OneClient(&c,
                  "GET /x HTTP/1.1\r\nHost: a\r\n\r\n"
                  "GET /stat HTTP/1.1\r\nHost: a\r\n\r\n", 2, false));
    BOOST_REQUIRE_EQUAL(c.m_results.size(), 2u);
    BOOST_CHECK_EQUAL(c.m_results[0].code, 200);
    BOOST_CHECK(has(c.m_results[0].body, "slow /x"));
    BOOST_CHECK_EQUAL(c.m_results[1].code, 200);
    BOOST_CHECK(has(c.m_results[1].body, "<frontend_net>"));
    BOOST_CHECK_EQUAL(closes, 1);
}

// An HTTP/1.0 stat request closes the connection after its response,
// and the session is closed through the filter chain.
BOOST_AUTO_TEST_CASE(test_filter_frontend_net_stat_http10)
{
    PipelinedClient c("unix:socket_fn");
    int closes = run_frontend(
        "<filter><port>unix:socket_fn</port>"
        "<stat-req>/stat</stat-req></filter>",
        OneClient(&c,
                  "GET /x HTTP/1.1\r\nHost: a\r\n\r\n"
                  "GET /stat HTTP/1.0\r\n\r\n", 2, true));
    BOOST_REQUIRE_EQUAL(c.m_results.size(), 2u);
    BOOST_CHECK(has(c.m_results[0].body, "slow /x"));
    BOOST_CHECK(has(c.m_results[1].body, "<frontend_net>"));
    BOOST_CHECK(c.m_closed);
    BOOST_CHECK_EQUAL(closes, 1);
}

// Likewise for a request refused by http-req-max: the refusal follows
// the response to the earlier request, then the session is closed
// through the filter chain.
BOOST_AUTO_TEST_CASE(test_filter_frontend_net_http_req_max_pipelined)
{
    PipelinedClient c("unix:socket_fn");
    int closes = run_frontend(
        "<filter><port>unix:socket_fn</port>"
        "<http-req-max>1</http-req-max></filter>",
        OneClient(&c,
                  "GET /x HTTP/1.1\r\nHost: a\r\n\r\n"
                  "GET /y HTTP/1.1\r\nHost: a\r\n\r\n", 2, true));
    BOOST_REQUIRE_EQUAL(c.m_results.size(), 2u);
    BOOST_CHECK_EQUAL(c.m_results[0].code, 200);
    BOOST_CHECK(has(c.m_results[0].body, "slow /x"));
    BOOST_CHECK_EQUAL(c.m_results[1].code, 500);
    BOOST_CHECK(c.m_closed);
    BOOST_CHECK_EQUAL(closes, 1);
}

// The same with an HTTP/1.0 request refused.
BOOST_AUTO_TEST_CASE(test_filter_frontend_net_http_req_max_http10)
{
    PipelinedClient c("unix:socket_fn");
    int closes = run_frontend(
        "<filter><port>unix:socket_fn</port>"
        "<http-req-max>1</http-req-max></filter>",
        OneClient(&c,
                  "GET /x HTTP/1.1\r\nHost: a\r\n\r\n"
                  "GET /y HTTP/1.0\r\n\r\n", 2, true));
    BOOST_REQUIRE_EQUAL(c.m_results.size(), 2u);
    BOOST_CHECK_EQUAL(c.m_results[1].code, 500);
    BOOST_CHECK(c.m_closed);
    BOOST_CHECK_EQUAL(closes, 1);
}

// A request pipelined after one that closes the connection is not
// handled, though the closing response waits for an earlier one.
BOOST_AUTO_TEST_CASE(test_filter_frontend_net_after_close_pipelined)
{
    PipelinedClient c("unix:socket_fn");
    int requests = 0;
    int closes = run_frontend(
        "<filter><port>unix:socket_fn</port>"
        "<stat-req>/stat</stat-req></filter>",
        OneClient(&c,
                  "GET /x HTTP/1.1\r\nHost: a\r\n\r\n"
                  "GET /stat HTTP/1.1\r\nHost: a\r\n"
                  "Connection: close\r\n\r\n"
                  "GET /z HTTP/1.1\r\nHost: a\r\n\r\n", 2, true),
        &requests);
    BOOST_REQUIRE_EQUAL(c.m_results.size(), 2u);
    BOOST_CHECK(has(c.m_results[0].body, "slow /x"));
    BOOST_CHECK(has(c.m_results[1].body, "<frontend_net>"));
    BOOST_CHECK(c.m_closed);
    BOOST_CHECK_EQUAL(requests, 1);
    BOOST_CHECK_EQUAL(closes, 1);
}

// A client may not pipeline without limit while its responses wait
// for an earlier one: it is disconnected.
BOOST_AUTO_TEST_CASE(test_filter_frontend_net_pipeline_limit)
{
    static std::string req = "GET /x HTTP/1.1\r\nHost: a\r\n\r\n";
    for (int i = 0; i < 70; i++)
        req += "GET /stat HTTP/1.1\r\nHost: a\r\n\r\n";
    PipelinedClient c("unix:socket_fn");
    int closes = run_frontend(
        "<filter><port>unix:socket_fn</port>"
        "<stat-req>/stat</stat-req></filter>",
        OneClient(&c, req.c_str(), 71, true));
    BOOST_CHECK(c.m_closed);
    BOOST_CHECK(c.m_results.size() < 64u);
    BOOST_CHECK_EQUAL(closes, 1);
}

// Likewise for Z39.50: a client that pipelines more requests than may
// be in progress at a time is disconnected, and the rest are not run.
// The requests used to be queued without limit, until the queue of the
// thread pool was full and the main thread blocked.
BOOST_AUTO_TEST_CASE(test_filter_frontend_net_z3950_pipeline_limit)
{
    static std::string req;
    for (int i = 0; i < 70; i++)
    {
        mp::odr odr;
        Z_APDU *apdu = zget_APDU(odr, Z_APDU_searchRequest);
        mp::util::pqf(odr, apdu, "x");
        apdu->u.searchRequest->num_databaseNames = 1;
        apdu->u.searchRequest->databaseNames = (char **)
            odr_malloc(odr, sizeof(char *));
        apdu->u.searchRequest->databaseNames[0] = odr_strdup(odr, "Default");
        ODR enc = odr_createmem(ODR_ENCODE);
        BOOST_REQUIRE(z_APDU(enc, &apdu, 0, 0));
        int len;
        char *buf = odr_getbuf(enc, &len, 0);
        req.append(buf, len);
        odr_destroy(enc);
    }
    PipelinedClient c("unix:socket_fn");
    int requests = 0;
    run_frontend(
        "<filter><port>unix:socket_fn</port><threads>2</threads></filter>",
        OneClient(&c, req.data(), 70, true, req.size()), &requests);
    BOOST_CHECK(c.m_closed);
    BOOST_CHECK(c.m_results.size() < 64u);
    BOOST_CHECK(requests <= 64);
}

// A client that disconnects while its request runs. The close package
// finishes first; the session must still be released when the request
// does, or connect-total would refuse the next connection.
struct DisconnectThenConnect
{
    DisconnectThenConnect(PipelinedClient *c1, PipelinedClient *c2) :
        m_c1(c1), m_c2(c2) {}
    void operator()()
    {
        boost::this_thread::sleep(boost::posix_time::milliseconds(300));
        m_c1->run("GET /x HTTP/1.1\r\nHost: a\r\n\r\n", 0, false, 100);
        boost::this_thread::sleep(boost::posix_time::milliseconds(600));
        m_c2->run("GET /y HTTP/1.1\r\nHost: a\r\n\r\n", 1, false);
    }
    PipelinedClient *m_c1;
    PipelinedClient *m_c2;
};

BOOST_AUTO_TEST_CASE(test_filter_frontend_net_disconnect_running)
{
    PipelinedClient c1("unix:socket_fn");
    PipelinedClient c2("unix:socket_fn");
    int closes = run_frontend(
        "<filter><port>unix:socket_fn</port>"
        "<connect-total>1</connect-total></filter>",
        DisconnectThenConnect(&c1, &c2));
    BOOST_REQUIRE_EQUAL(c2.m_results.size(), 1u);
    BOOST_CHECK(has(c2.m_results[0].body, "slow /y"));
    BOOST_CHECK_EQUAL(closes, 2);
}
#endif

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */

