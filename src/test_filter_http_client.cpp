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

#include "filter_http_client.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <yaz/comstack.h>
#include <yaz/zgdu.h>
#include <yaz/poll.h>
#include <libxml/parser.h>
#include <boost/thread/thread.hpp>

#ifdef _WIN32
#include <winsock2.h>
typedef int socklen_t;
#else
#include <sys/socket.h>
#include <netinet/in.h>
#endif

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

// An HTTP server on a port of its own on 127.0.0.1 that answers one
// request, if one comes within 10 seconds. The body of its response is the path of the request, and
// "+header" if the request had an X-Metaproxy-Proxy header.
class OneShotServer {
public:
    OneShotServer() : m_cs(0), m_port(0) {
        void *ap;
        m_cs = cs_create_host("tcp:127.0.0.1:0", 1, &ap);
        if (!m_cs || cs_bind(m_cs, ap, CS_SERVER) < 0)
            return;
        struct sockaddr_in addr;
        socklen_t len = sizeof addr;
        if (getsockname(cs_fileno(m_cs), (struct sockaddr *) &addr,
                        &len) == 0)
            m_port = ntohs(addr.sin_port);
    }
    ~OneShotServer() {
        if (m_cs)
            cs_close(m_cs);
    }
    int port() const { return m_port; }
    void operator() () {
        struct yaz_poll_fd fd;
        fd.fd = cs_fileno(m_cs);
        fd.input_mask = yaz_poll_read;
        if (yaz_poll(&fd, 1, 10, 0) <= 0 || cs_listen(m_cs, 0, 0) < 0)
            return;
        COMSTACK c = cs_accept(m_cs);
        if (!c)
            return;
        char *buf = 0;
        int size = 0;
        int r = cs_get(c, &buf, &size);
        if (r > 0)
        {
            ODR dec = odr_createmem(ODR_DECODE);
            ODR enc = odr_createmem(ODR_ENCODE);
            Z_GDU *req = 0;
            odr_setbuf(dec, buf, r, 0);
            if (z_GDU(dec, &req, 0, 0) && req->which == Z_GDU_HTTP_Request)
            {
                Z_HTTP_Request *hreq = req->u.HTTP_Request;
                std::string body = hreq->path;
                if (z_HTTP_header_lookup(hreq->headers, "X-Metaproxy-Proxy"))
                    body += "+header";
                Z_GDU *res = z_get_HTTP_Response(enc, 200);
                Z_HTTP_Response *hres = res->u.HTTP_Response;
                hres->content_buf = odr_strdup(enc, body.c_str());
                hres->content_len = (int) body.length();
                if (z_GDU(enc, &res, 0, 0))
                {
                    int len;
                    char *out = odr_getbuf(enc, &len, 0);
                    cs_put(c, out, len);
                }
            }
            odr_destroy(dec);
            odr_destroy(enc);
        }
        xfree(buf);
        cs_close(c);
    }
private:
    COMSTACK m_cs;
    int m_port;
};

struct RunServer {
    OneShotServer *s;
    void operator() () { (*s)(); }
};

// Sends GET url, with copies of the header X-Metaproxy-Proxy: proxy,
// through http_client configured with conf; returns the response code
// and body.
static std::string get(const char *conf, const std::string &url,
                       const std::string &proxy, int copies = 1)
{
    mp::RouterChain router;
    mp::filter::HTTPClient client;
    xmlDocPtr doc = xmlParseMemory(conf, (int) strlen(conf));
    BOOST_REQUIRE(doc);
    client.configure(xmlDocGetRootElement(doc), false, 0);
    xmlFreeDoc(doc);
    router.append(client);

    mp::odr odr;
    Z_GDU *gdu = z_get_HTTP_Request_uri(odr, url.c_str(), 0, 0);
    Z_HTTP_Request *hreq = gdu->u.HTTP_Request;
    hreq->method = odr_strdup(odr, "GET");
    // a proxy request has the full URL as path
    hreq->path = odr_strdup(odr, url.c_str());
    for (int i = 0; i < copies; i++)
        z_HTTP_header_add(odr, &hreq->headers, "X-Metaproxy-Proxy",
                          proxy.c_str());
    mp::Package pack;
    pack.request() = gdu;
    pack.router(router).move();
    Z_GDU *res = pack.response().get();
    if (!res || res->which != Z_GDU_HTTP_Response)
        return "-";
    Z_HTTP_Response *hres = res->u.HTTP_Response;
    char code[20];
    sprintf(code, "%d ", hres->code);
    return code + std::string(hres->content_buf ? hres->content_buf : "",
                              hres->content_len);
}

// Nothing listens on port 1 of 127.0.0.1.
#define REFUSED "127.0.0.1:1"

// By default the header is ignored, and not passed on, even if it is
// there twice: the request goes to the server, not to the proxy that
// the header names.
BOOST_AUTO_TEST_CASE( test_filter_http_client_proxy_header_ignored )
{
    OneShotServer server;
    BOOST_REQUIRE(server.port());
    RunServer run = { &server };
    boost::thread t(run);
    char url[100];
    sprintf(url, "http://127.0.0.1:%d/x", server.port());
    BOOST_CHECK_EQUAL(get("<filter type=\"http_client\"/>", url, REFUSED, 2),
                      "200 /x");
    t.join();
}

// With proxy-header, the header names the proxy: the request goes to
// the server as proxy, with the full URL, and without the header.
BOOST_AUTO_TEST_CASE( test_filter_http_client_proxy_header_enabled )
{
    OneShotServer server;
    BOOST_REQUIRE(server.port());
    RunServer run = { &server };
    boost::thread t(run);
    char proxy[100];
    sprintf(proxy, "127.0.0.1:%d", server.port());
    BOOST_CHECK_EQUAL(get("<filter type=\"http_client\">"
                          "<proxy-header>true</proxy-header></filter>",
                          "http://" REFUSED "/x", proxy),
                      "200 http://" REFUSED "/x");
    t.join();
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */
