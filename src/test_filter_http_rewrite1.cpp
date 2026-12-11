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
#include <string.h>

#include "filter_http_rewrite1.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <libxml/parser.h>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

// Backend: answers an HTTP request with an HTML page, with nothing,
// or with a Z39.50 close, by mode.
class FilterBackend: public mp::filter::Base {
public:
    enum Mode { Html, NoResponse, Z3950 };
    Mode mode;
    FilterBackend(Mode m) : mode(m) {}
    void process(mp::Package &package) const {
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_HTTP_Request)
            return;
        mp::odr odr;
        if (mode == Html)
        {
            Z_GDU *res = odr.create_HTTP_Response(
                package.session(), gdu->u.HTTP_Request, 200);
            Z_HTTP_Response *hres = res->u.HTTP_Response;
            z_HTTP_header_set(odr, &hres->headers, "Content-Type",
                              "text/html");
            hres->content_buf = odr_strdup(odr, "hello world");
            hres->content_len = strlen(hres->content_buf);
            package.response() = res;
        }
        else if (mode == Z3950)
        {
            package.response() =
                odr.create_close(0, Z_Close_systemProblem, 0);
            package.session().close();
        }
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
};

// Sends an HTTP request through http_rewrite1, which replaces world
// with there in HTML, and the backend; returns the response.
static Z_GDU *rewrite(FilterBackend::Mode mode, mp::Package &pack)
{
    mp::RouterChain router;
    mp::filter::HttpRewrite1 rewrite1;
    FilterBackend backend(mode);
    const char *conf =
        "<filter type=\"http_rewrite1\">"
        "<replace content-type=\"text/html\" pattern=\"world\""
        " replacement=\"there\"/>"
        "</filter>";
    xmlDocPtr doc = xmlParseMemory(conf, strlen(conf));
    BOOST_REQUIRE(doc);
    rewrite1.configure(xmlDocGetRootElement(doc), false, 0);
    xmlFreeDoc(doc);
    router.append(rewrite1);
    router.append(backend);

    mp::odr odr;
    Z_GDU *gdu = z_get_HTTP_Request_host_path(odr, "localhost", "/");
    gdu->u.HTTP_Request->method = odr_strdup(odr, "GET");
    pack.request() = gdu;
    pack.router(router).move();
    return pack.response().get();
}

BOOST_AUTO_TEST_CASE( test_filter_http_rewrite1_html )
{
    mp::Package pack;
    Z_GDU *gdu = rewrite(FilterBackend::Html, pack);
    BOOST_REQUIRE(gdu && gdu->which == Z_GDU_HTTP_Response);
    Z_HTTP_Response *hres = gdu->u.HTTP_Response;
    BOOST_CHECK_EQUAL(std::string(hres->content_buf, hres->content_len),
                      "hello there");
}

// The response used to be read as HTTP, whether there was one or not.
BOOST_AUTO_TEST_CASE( test_filter_http_rewrite1_no_response )
{
    mp::Package pack;
    BOOST_CHECK(!rewrite(FilterBackend::NoResponse, pack));
}

BOOST_AUTO_TEST_CASE( test_filter_http_rewrite1_z3950_response )
{
    mp::Package pack;
    Z_GDU *gdu = rewrite(FilterBackend::Z3950, pack);
    BOOST_REQUIRE(gdu && gdu->which == Z_GDU_Z3950);
    BOOST_CHECK_EQUAL(gdu->u.z3950->which, Z_APDU_close);
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */
