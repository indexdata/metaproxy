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

// Tests of the SRU responses built by sru_util, through the
// zeerex_explain and sru_z3950 filters.

#include "config.hpp"
#include <iostream>
#include <string.h>
#include <string>

#include "filter_zeerex_explain.hpp"
#include "filter_sru_to_z3950.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <libxml/parser.h>
#include <yaz/zgdu.h>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

struct Response {
    int code;
    std::string content;
};

// Sends an HTTP request through filter f; host is the Host header.
static Response send(mp::filter::Base &f, const char *method,
                     const char *path, const char *host,
                     const char *content_type, const char *content)
{
    mp::RouterChain router;
    router.append(f);
    mp::odr odr;
    Z_GDU *gdu = z_get_HTTP_Request(odr);
    Z_HTTP_Request *req = gdu->u.HTTP_Request;
    req->method = odr_strdup(odr, method);
    req->path = odr_strdup(odr, path);
    z_HTTP_header_add(odr, &req->headers, "Host", host);
    if (content_type)
        z_HTTP_header_add(odr, &req->headers, "Content-Type", content_type);
    if (content)
    {
        req->content_buf = odr_strdup(odr, content);
        req->content_len = strlen(content);
    }
    mp::Package pack;
    pack.request() = gdu;
    pack.router(router).move();

    Response r;
    r.code = 0;
    Z_GDU *res = pack.response().get();
    BOOST_REQUIRE(res && res->which == Z_GDU_HTTP_Response);
    r.code = res->u.HTTP_Response->code;
    if (res->u.HTTP_Response->content_buf)
        r.content.assign(res->u.HTTP_Response->content_buf,
                         res->u.HTTP_Response->content_len);
    return r;
}

static bool well_formed(const std::string &s)
{
    xmlDocPtr doc = xmlParseMemory(s.c_str(), s.length());
    if (!doc)
        return false;
    xmlFreeDoc(doc);
    return true;
}

static const char *soap_fault =
    "<SOAP-ENV:Envelope"
    " xmlns:SOAP-ENV=\"http://schemas.xmlsoap.org/soap/envelope/\">"
    "<SOAP-ENV:Body><SOAP-ENV:Fault>"
    "<faultcode>c</faultcode><faultstring>s</faultstring>"
    "</SOAP-ENV:Fault></SOAP-ENV:Body></SOAP-ENV:Envelope>";

// The filter keeps pointers into the configuration, so the caller
// frees it when done.
static xmlDocPtr configure_zeerex(mp::filter::ZeeRexExplain &f)
{
    const char *conf =
        "<filter type=\"zeerex_explain\""
        " xmlns=\"http://indexdata.com/metaproxy\">"
        "<database name=\"Default\">"
        "<explain xmlns=\"http://explain.z3950.org/dtd/2.0/\">"
        "<serverInfo><host>h</host></serverInfo></explain>"
        "</database></filter>";
    xmlDocPtr doc = xmlParseMemory(conf, strlen(conf));
    BOOST_REQUIRE(doc);
    f.configure(xmlDocGetRootElement(doc), false, 0);
    return doc;
}

// A request that is not SRU gets the explain record. For a PUT the
// SOAP package of the request is 0; for this POST it is not generic.
BOOST_AUTO_TEST_CASE( test_sru_util_zeerex_not_sru )
{
    mp::filter::ZeeRexExplain f;
    xmlDocPtr doc = configure_zeerex(f);
    Response r = send(f, "PUT", "/Default", "x:80", "text/plain", "hello");
    BOOST_CHECK_EQUAL(r.code, 200);
    BOOST_CHECK(r.content.find("explainResponse") != std::string::npos);
    BOOST_CHECK(well_formed(r.content));

    r = send(f, "POST", "/Default", "x:80", "text/plain", "hello");
    BOOST_CHECK_EQUAL(r.code, 200);
    BOOST_CHECK(r.content.find("explainResponse") != std::string::npos);
    BOOST_CHECK(well_formed(r.content));
    xmlFreeDoc(doc);
}

// A SOAP Fault as request: the response must not be written into it.
BOOST_AUTO_TEST_CASE( test_sru_util_zeerex_soap_fault )
{
    mp::filter::ZeeRexExplain f;
    xmlDocPtr doc = configure_zeerex(f);
    Response r = send(f, "POST", "/Default", "x:80", "text/xml", soap_fault);
    BOOST_CHECK_EQUAL(r.code, 200);
    BOOST_CHECK(r.content.find("explainResponse") != std::string::npos);
    BOOST_CHECK(r.content.find("Fault") == std::string::npos);
    xmlFreeDoc(doc);
}

BOOST_AUTO_TEST_CASE( test_sru_util_sru_z3950_soap_fault )
{
    mp::filter::SRUtoZ3950 f;
    Response r = send(f, "POST", "/Default", "x:80", "text/xml", soap_fault);
    BOOST_CHECK_EQUAL(r.code, 200);
    BOOST_CHECK(r.content.find("explainResponse") != std::string::npos);
    BOOST_CHECK(r.content.find("Fault") == std::string::npos);
}

// The default explain record holds the Host header and the database
// of the request, which must be escaped.
BOOST_AUTO_TEST_CASE( test_sru_util_explain_escape )
{
    mp::filter::SRUtoZ3950 f;
    Response r = send(f, "GET",
                      "/D<b>?version=1.2&operation=explain"
                      "&recordPacking=string",
                      "a<i>&b:8<0", 0, 0);
    BOOST_CHECK_EQUAL(r.code, 200);
    BOOST_CHECK(well_formed(r.content));
    // recordPacking string: the record is escaped once more
    BOOST_CHECK_MESSAGE(r.content.find("a&amp;lt;i&amp;gt;&amp;amp;b")
                        != std::string::npos, r.content);
    BOOST_CHECK(r.content.find("D&amp;lt;b&amp;gt;") != std::string::npos);
    BOOST_CHECK(r.content.find("&lt;i&gt;") == std::string::npos);
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */
