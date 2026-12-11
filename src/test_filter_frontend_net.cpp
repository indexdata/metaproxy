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

// Answers HTTP requests after a delay, so that their responses come
// back from the thread pool after later pipelined requests were read,
// and counts the close packages it sees.
class FilterSlowHTTP : public mp::filter::Base
{
public:
    FilterSlowHTTP() : m_closes(0) {}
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
            boost::this_thread::sleep(boost::posix_time::milliseconds(300));
            mp::odr odr;
            package.response() = odr.create_HTTP_Response(
                package.session(), gdu->u.HTTP_Request, 200);
        }
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
    int closes() const
    {
        boost::mutex::scoped_lock lock(m_mutex);
        return m_closes;
    }
private:
    mutable boost::mutex m_mutex;
    mutable int m_closes;
};

// Sends the given bytes in one write and collects the status codes of
// the HTTP responses until it has the expected number, the server
// closes, or 3 seconds pass. Then it closes the connection.
struct PipelinedClient
{
    PipelinedClient(const char *addr, const char *req, size_t expect,
                    std::vector<int> *codes) :
        m_addr(addr), m_req(req), m_expect(expect), m_codes(codes) {}
    void operator()()
    {
        boost::this_thread::sleep(boost::posix_time::milliseconds(300));
        void *ap;
        COMSTACK cs = cs_create_host(m_addr, 1, &ap);
        if (!cs)
            return;
        if (cs_connect(cs, ap) == 0 &&
            cs_put(cs, const_cast<char *>(m_req), strlen(m_req)) == 0)
        {
            cs_set_blocking(cs, 0);
            char *buf = 0;
            int size = 0;
            time_t end = time(0) + 3;
            while (m_codes->size() < m_expect && time(0) < end)
            {
                yaz_poll_fd fd;
                fd.fd = cs_fileno(cs);
                fd.input_mask = yaz_poll_read;
                if (yaz_poll(&fd, 1, 1, 0) <= 0)
                    continue;
                int r = cs_get(cs, &buf, &size);
                if (r == 1)
                    continue;
                if (r <= 0)
                    break;
                ODR odr = odr_createmem(ODR_DECODE);
                Z_GDU *gdu = 0;
                odr_setbuf(odr, buf, r, 0);
                if (z_GDU(odr, &gdu, 0, 0) && gdu->which == Z_GDU_HTTP_Response)
                    m_codes->push_back(gdu->u.HTTP_Response->code);
                odr_destroy(odr);
            }
            xfree(buf);
        }
        cs_close(cs);
    }
    const char *m_addr;
    const char *m_req;
    size_t m_expect;
    std::vector<int> *m_codes;
};

static void run_pipelined(const char *filter_xml, const char *req,
                          size_t expect, std::vector<int> &codes,
                          int &closes)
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

    boost::thread client(
        PipelinedClient("unix:socket_fn", req, expect, &codes));
    mp::Package pack;
    pack.router(router).move();
    client.join();
    closes = filter_slow.closes();
}

#ifndef _WIN32
// A stat request pipelined after a request that is still in the thread
// pool must not delete the session that the queued request refers to.
BOOST_AUTO_TEST_CASE(test_filter_frontend_net_stat_pipelined)
{
    std::vector<int> codes;
    int closes = 0;
    run_pipelined(
        "<filter><port>unix:socket_fn</port>"
        "<stat-req>/stat</stat-req></filter>",
        "GET /x HTTP/1.1\r\nHost: a\r\n\r\n"
        "GET /stat HTTP/1.1\r\nHost: a\r\n\r\n",
        2, codes, closes);
    // The stat is answered at once, then the queued request.
    BOOST_REQUIRE_EQUAL(codes.size(), 2u);
    BOOST_CHECK_EQUAL(codes[0], 200);
    BOOST_CHECK_EQUAL(codes[1], 200);
    BOOST_CHECK_EQUAL(closes, 1);
}

// Likewise for a request refused by http-req-max: the session is closed
// through the filter chain once the queued request is done.
BOOST_AUTO_TEST_CASE(test_filter_frontend_net_http_req_max_pipelined)
{
    std::vector<int> codes;
    int closes = 0;
    run_pipelined(
        "<filter><port>unix:socket_fn</port>"
        "<http-req-max>1</http-req-max></filter>",
        "GET /x HTTP/1.1\r\nHost: a\r\n\r\n"
        "GET /y HTTP/1.1\r\nHost: a\r\n\r\n",
        2, codes, closes);
    BOOST_REQUIRE_EQUAL(codes.size(), 1u);
    BOOST_CHECK_EQUAL(codes[0], 500);
    BOOST_CHECK_EQUAL(closes, 1);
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

