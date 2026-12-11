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

#include "filter_http_client.hpp"
#include "filter_http_rewrite.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <boost/regex.hpp>
#include <boost/lexical_cast.hpp>

#include <yaz/log.h>
#include <libxml/parser.h>
#include <string.h>
#include <time.h>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK

#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

BOOST_AUTO_TEST_CASE( test_filter_rewrite_1 )
{
    try
    {
        mp::RouterChain router;
        mp::filter::HttpRewrite fhr;

        std::string xmlconf =
            "<?xml version='1.0'?>\n"
            "<filter xmlns='http://indexdata.com/metaproxy'\n"
            "        id='rewrite1' type='http_rewrite'>\n"
            " <request verbose=\"1\">\n"
            "  <rule name=\"null\"/>\n"
            "  <rule name=\"url\">\n"
            "     <rewrite from='"
    "(?&lt;proto>https?://)(?&lt;pxhost>[^ /?#]+)/(?&lt;pxpath>[^ /]+)"
    "/(?&lt;host>[^ /]+)(?&lt;path>[^ ]*)'\n"
            "            to='${proto}${host}${path}' />\n"
            "     <rewrite from='(?:Host: )(.*)'\n"
            "            to='Host: ${host}' />\n"
            "  </rule>\n"
            "  <content type=\"headers\">\n"
            "    <within header=\"link\" rule=\"null\"/>\n"
            "    <within reqline=\"1\" rule=\"url\"/>\n"
            "  </content>\n"
            " </request>\n"
            " <response verbose=\"1\">\n"
            "  <rule name=\"null\"/>\n"
            "  <rule name=\"cx\">\n"
            "     <rewrite from='^cx' to='cy'/>\n"
            "  </rule>\n"
            "  <rule name=\"url\">\n"
            "     <rewrite from='foo' to='bar'/>\n"
            "     <rewrite from='"
    "(?&lt;proto>https?://)(?&lt;host>[^/?# &quot;&apos;>]+)/(?&lt;path>[^  &quot;&apos;>]+)'\n"
            "            to='${proto}${pxhost}/${pxpath}/${host}/${path}' />\n"
            "  </rule>\n"
            "  <content type=\"headers\">\n"
            "    <within header=\"link\" rule=\"url\"/>\n"
            "  </content>\n"
            "  <content type=\"html\" mime=\"text/xml|text/html\">\n"
            "    <within tag=\"body\" attr=\"background\" rule=\"null\"/>\n"
            "    <within tag=\"script\" attr=\"#text\" type=\"quoted-literal\" rule=\"url\"/>\n"
            "    <within tag=\"style\" attr=\"#text\" rule=\"url\"/>\n"
            "    <within attr=\"href|src\" rule=\"url,cx\"/>\n"
            "    <within attr=\"onclick\" type=\"quoted-literal\" rule=\"url\"/>\n"
            "  </content>\n"
            "  <content type=\"quoted-literal\" mime=\".*javascript\">\n"
            "    <within rule=\"url\"/>\n"
            "  </content>\n"
            " </response>\n"
            "</filter>\n"
        ;

        std::cout << xmlconf;

        // reading and parsing XML conf
        xmlDocPtr doc = xmlParseMemory(xmlconf.c_str(), xmlconf.size());
        BOOST_CHECK(doc);
        xmlNode *root_element = xmlDocGetRootElement(doc);
        fhr.configure(root_element, true, "");
        xmlFreeDoc(doc);

        router.append(fhr);

        // create an http request
        mp::Package pack;

        mp::odr odr;
        Z_GDU *gdu_req = z_get_HTTP_Request_uri(odr,
            "https://proxyhost/proxypath/targetsite/page1.html", 0, 1);

        Z_HTTP_Request *hreq = gdu_req->u.HTTP_Request;
        z_HTTP_header_set(odr, &hreq->headers,
                          "X-Metaproxy-SkipLink", ".* skiplink.com" );
        pack.request() = gdu_req;

        //create the http response

        const char *resp_buf =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/html\r\n"
            "Link: <http://targetsite/file.xml>; rel=absolute\r\n"
            "Link: </dir/file.xml>; rel=relative\r\n"
            "\r\n"
            "<html><head><title>Hello proxy!</title>"
            "<style>"
            "body {"
            "  background-image:url('http://targetsite/images/bg.png');"
            "}"
            "</style>"
            "</head>"
            "<script>var jslink=\"http://targetsite/webservice.xml\";"
            "for (i = 0; i<foo; i++) ;\n"
            "var some=\"foo\"; foo=1;"
            "</script>"
            "<body>"
            "<p>Welcome to our website. It doesn't make it easy to get pro"
            "xified"
            "<a href=\"http://targetsite/page2.html\">"
            "  An absolute link</a>"
            "<a target=_blank href=\"http://targetsite/page3.html\">"
            "  Another abs link</a>"
            "<a href=\"/docs/page4.html\" />"
            "<A href=\"cxcx\" />"
            "<a HREF=\"cx \" onclick=\"foo(&quot;foo&quot;);\"/>\n"
            "<a href=\"http://www.skiplink.com/page5.html\">skip</a>\n"
            "</body></html>";

        const char *resp_expected =
            "HTTP/1.1 200 OK\r\n"
            "Content-Length: 686\r\n"
            "Content-Type: text/html\r\n"
            "Link: <http://proxyhost/proxypath/targetsite/file.xml>; rel=absolute\r\n"
            "Link: </dir/file.xml>; rel=relative\r\n"
            "\r\n"
            "<html><head><title>Hello proxy!</title>"
            "<style>"
            "body {"
            "  background-image:url('http://proxyhost/proxypath/targetsite/images/bg.png');"
            "}"
            "</style>"
            "</head>"
            "<script>var jslink=\"http://proxyhost/proxypath/targetsite/webservice.xml\";"
            "for (i = 0; i<foo; i++) ;\n"
            "var some=\"bar\"; foo=1;"
            "</script>"
            "<body>"
            "<p>Welcome to our website. It doesn't make it easy to get pro"
            "xified"
            "<a href=\"http://proxyhost/proxypath/targetsite/page2.html\">"
            "  An absolute link</a>"
            "<a target=_blank href=\"http://proxyhost/proxypath/targetsite/page3.html\">"
            "  Another abs link</a>"
            "<a href=\"/docs/page4.html\"/>"
            "<A href=\"cycx\"/>"
            "<a HREF=\"cy \" onclick=\"foo(&quot;bar&quot;);\"/>\n"
            "<a href=\"http://www.skiplink.com/page5.html\">skip</a>\n"
            "</body></html>";

        Z_GDU *gdu_res;
        mp::odr dec(ODR_DECODE);
        mp::odr enc(ODR_ENCODE);
        odr_setbuf(dec, (char *) resp_buf, strlen(resp_buf), 0);
        int r = z_GDU(dec, &gdu_res, 0, 0);

        BOOST_CHECK(r);
        if (r)
        {
            BOOST_CHECK_EQUAL(gdu_res->which, Z_GDU_HTTP_Response);

            pack.response() = gdu_res;

            //feed to the router
            pack.router(router).move();

            //analyze the response
            Z_GDU *gdu_res_rew = pack.response().get();
            BOOST_CHECK(gdu_res_rew);
            BOOST_CHECK_EQUAL(gdu_res_rew->which, Z_GDU_HTTP_Response);

            Z_HTTP_Response *hres = gdu_res_rew->u.HTTP_Response;
            BOOST_CHECK(hres);

            z_GDU(enc, &gdu_res_rew, 0, 0);
            char *resp_result;
            int resp_result_len;
            resp_result = odr_getbuf(enc, &resp_result_len, 0);

            int equal = ((size_t) resp_result_len == strlen(resp_expected))
                && !memcmp(resp_result, resp_expected, resp_result_len);
            BOOST_CHECK(equal);

            if (!equal)
            {
                //compare buffers
                std::cout << "Expected result:\n" << resp_expected << "\n";
                std::cout << "Got result:\n";
                fflush(stdout);
                fwrite(resp_result, 1, resp_result_len, stdout);
                fflush(stdout);
                std::cout << "\nGot result buf len: " << resp_result_len
                          << "\n";
            }
        }
    }
    catch (std::exception & e) {
        std::cout << e.what();
        std::cout << std::endl;
        BOOST_CHECK (false);
    }
}

// X-Metaproxy-SkipLink patterns come from the client: one that does not
// compile, or that is too complex to match, must be ignored, not end
// the process with an exception.
BOOST_AUTO_TEST_CASE( test_filter_rewrite_skiplink_bad_regex )
{
    mp::RouterChain router;
    mp::filter::HttpRewrite fhr;

    std::string xmlconf =
        "<?xml version='1.0'?>\n"
        "<filter xmlns='http://indexdata.com/metaproxy'\n"
        "        id='rewrite1' type='http_rewrite'>\n"
        " <response>\n"
        "  <rule name=\"url\">\n"
        "     <rewrite from='http://targetsite/(?&lt;p>[a-z0-9.]*)'\n"
        "              to='http://proxy/${p}'/>\n"
        "  </rule>\n"
        "  <content type=\"html\" mime=\"text/html\">\n"
        "    <within attr=\"href\" rule=\"url\"/>\n"
        "  </content>\n"
        " </response>\n"
        "</filter>\n";
    xmlDocPtr doc = xmlParseMemory(xmlconf.c_str(), xmlconf.size());
    BOOST_REQUIRE(doc);
    fhr.configure(xmlDocGetRootElement(doc), true, "");
    xmlFreeDoc(doc);
    router.append(fhr);

    mp::Package pack;
    mp::odr odr;
    Z_GDU *gdu_req = z_get_HTTP_Request_uri(odr,
        "http://proxy/page1.html", 0, 1);
    Z_HTTP_Request *hreq = gdu_req->u.HTTP_Request;
    // a page pattern that does not compile
    z_HTTP_header_add(odr, &hreq->headers, "X-Metaproxy-SkipLink", "( x");
    // a link pattern that does not compile
    z_HTTP_header_add(odr, &hreq->headers, "X-Metaproxy-SkipLink",
                      "page1 [x");
    // a link pattern that backtracks exponentially on the long link
    z_HTTP_header_add(odr, &hreq->headers, "X-Metaproxy-SkipLink",
                      "page1 (a|aa)*(a|aa)*(a|aa)*c$");
    pack.request() = gdu_req;

    std::string body =
        "<html><body>"
        "<a href=\"http://targetsite/page2.html\">x</a>"
        "<a href=\"http://targetsite/"
        + std::string(40, 'a') + "b\">y</a>"
        "</body></html>";
    std::string resp_buf =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/html\r\n"
        "Content-Length: " + mp::util::to_string(body.length()) + "\r\n"
        "\r\n" + body;

    Z_GDU *gdu_res;
    mp::odr dec(ODR_DECODE);
    odr_setbuf(dec, (char *) resp_buf.c_str(), resp_buf.length(), 0);
    BOOST_REQUIRE(z_GDU(dec, &gdu_res, 0, 0));
    pack.response() = gdu_res;

    try
    {
        pack.router(router).move();
    }
    catch (std::exception &e)
    {
        BOOST_ERROR(std::string("exception: ") + e.what());
        return;
    }
    Z_GDU *gdu = pack.response().get();
    BOOST_REQUIRE(gdu && gdu->which == Z_GDU_HTTP_Response);
    std::string result(gdu->u.HTTP_Response->content_buf,
                       gdu->u.HTTP_Response->content_len);
    BOOST_CHECK(result.find("http://proxy/page2.html") != std::string::npos);
    BOOST_CHECK(result.find("targetsite") == std::string::npos);
}

BOOST_AUTO_TEST_CASE( test_filter_rewrite_2 )
{
    try
    {
        mp::RouterChain router;
        mp::filter::HttpRewrite fhr;

        std::string xmlconf =
            "<?xml version='1.0'?>\n"
            "<filter xmlns='http://indexdata.com/metaproxy'\n"
            "        id='rewrite1' type='http_rewrite'>\n"
            " <request verbose=\"1\">\n"
            "  <rule name=\"null\"/>\n"
            "  <rule name=\"url\">\n"
            "     <rewrite from='"
    "(?&lt;proto>https?://)(?&lt;pxhost>[^ /?#]+)/(?&lt;pxpath>[^ /]+)"
    "/(?&lt;host>[^ /]+)(?&lt;path>[^ ]*)'\n"
            "            to='${proto}${host}${path}' />\n"
            "     <rewrite from='(?:Host: )(.*)'\n"
            "            to='Host: ${host}' />\n"
            "  </rule>\n"
            "  <content type=\"headers\">\n"
            "    <within header=\"link\" rule=\"null\"/>\n"
            "    <within reqline=\"1\" rule=\"url\"/>\n"
            "  </content>\n"
            " </request>\n"
            " <response verbose=\"1\">\n"
            "  <rule name=\"null\"/>\n"
            "  <rule name=\"url\">\n"
            "     <rewrite from='foo' to='bar'/>\n"
            "     <rewrite from='^cx' to='cy'/>\n"
            "     <rewrite from='"
    "(?&lt;proto>https?://)(?&lt;host>[^/?# &quot;&apos;>]+)/(?&lt;path>[^  &quot;&apos;>]+)'\n"
            "            to='${proto}${pxhost}/${pxpath}/${host}/${path}' />\n"
            "  </rule>\n"
            "  <content type=\"headers\">\n"
            "    <within header=\"link\" rule=\"url\"/>\n"
            "  </content>\n"
            "  <content type=\"quoted-literal\" mime=\".*javascript\">\n"
            "    <within rule=\"url\"/>\n"
            "  </content>\n"
            " </response>\n"
            "</filter>\n"
        ;

        std::cout << xmlconf;

        // reading and parsing XML conf
        xmlDocPtr doc = xmlParseMemory(xmlconf.c_str(), xmlconf.size());
        BOOST_CHECK(doc);
        xmlNode *root_element = xmlDocGetRootElement(doc);
        fhr.configure(root_element, true, "");
        xmlFreeDoc(doc);

        router.append(fhr);

        // create an http request
        mp::Package pack;

        mp::odr odr;
        Z_GDU *gdu_req = z_get_HTTP_Request_uri(odr,
        "http://proxyhost/proxypath/targetsite/page1.html", 0, 1);

        pack.request() = gdu_req;

        //create the http response

        const char *resp_buf =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: application/javascript\r\n"
            "Link: <http://targetsite/file.xml>; rel=absolute\r\n"
            "Link: </dir/file.xml>; rel=relative\r\n"
            "\r\n"
            "// \"\n"
            "my.location = 'http://targetsite/images/bg.png';\n"
            "my.other = \"http://targetsite/images/fg.png\";\n"
            "my.thrd = \"other\";\n"
            "// \"http://targetsite/images/bg.png\n";

        const char *resp_expected =
            "HTTP/1.1 200 OK\r\n"
            "Content-Length: 195\r\n"
            "Content-Type: application/javascript\r\n"
            "Link: <http://proxyhost/proxypath/targetsite/file.xml>; rel=absolute\r\n"
            "Link: </dir/file.xml>; rel=relative\r\n"
            "\r\n"
            "// \"\n"
            "my.location = 'http://proxyhost/proxypath/targetsite/images/bg.png';\n"
            "my.other = \"http://proxyhost/proxypath/targetsite/images/fg.png\";\n"
            "my.thrd = \"other\";\n"
            "// \"http://targetsite/images/bg.png\n";

        Z_GDU *gdu_res;
        mp::odr dec(ODR_DECODE);
        mp::odr enc(ODR_ENCODE);
        odr_setbuf(dec, (char *) resp_buf, strlen(resp_buf), 0);
        int r = z_GDU(dec, &gdu_res, 0, 0);

        BOOST_CHECK(r);
        if (r)
        {
            BOOST_CHECK_EQUAL(gdu_res->which, Z_GDU_HTTP_Response);

            pack.response() = gdu_res;

            //feed to the router
            pack.router(router).move();

            //analyze the response
            Z_GDU *gdu_res_rew = pack.response().get();
            BOOST_CHECK(gdu_res_rew);
            BOOST_CHECK_EQUAL(gdu_res_rew->which, Z_GDU_HTTP_Response);

            Z_HTTP_Response *hres = gdu_res_rew->u.HTTP_Response;
            BOOST_CHECK(hres);

            z_GDU(enc, &gdu_res_rew, 0, 0);
            char *resp_result;
            int resp_result_len;
            resp_result = odr_getbuf(enc, &resp_result_len, 0);

            int equal = ((size_t) resp_result_len == strlen(resp_expected))
                && !memcmp(resp_result, resp_expected, resp_result_len);
            BOOST_CHECK(equal);

            if (!equal)
            {
                //compare buffers
                std::cout << "Expected result:\n" << resp_expected << "\n";
                std::cout << "Got result:\n";
                fflush(stdout);
                fwrite(resp_result, 1, resp_result_len, stdout);
                fflush(stdout);
                std::cout << "\nGot result buf len: " << resp_result_len
                          << "\n";
            }
        }
    }
    catch (std::exception & e) {
        std::cout << e.what();
        std::cout << std::endl;
        BOOST_CHECK (false);
    }
}

// Backend: keeps the body of the request, and answers with an HTML
// page of the given body.
class HtmlBackend : public mp::filter::Base {
public:
    std::string page;
    mutable std::string request_body;
    mutable std::string request_length;  // its Content-Length header
    void process(mp::Package &package) const {
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_HTTP_Request)
            return;
        Z_HTTP_Request *hreq = gdu->u.HTTP_Request;
        request_body.assign(hreq->content_buf ? hreq->content_buf : "",
                            hreq->content_len);
        const char *len = z_HTTP_header_lookup(hreq->headers,
                                               "Content-Length");
        request_length = len ? len : "";
        mp::odr odr;
        Z_GDU *res = odr.create_HTTP_Response(package.session(), hreq, 200);
        Z_HTTP_Response *hres = res->u.HTTP_Response;
        z_HTTP_header_set(odr, &hres->headers, "Content-Type", "text/html");
        hres->content_buf = odr_strdup(odr, page.c_str());
        hres->content_len = (int) page.length();
        package.response() = res;
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
};

// Runs a request with body req_body (a POST if not empty) through
// http_rewrite with the given rules, which apply to the text of p
// elements in the request and the response; returns the body of the
// response.
static std::string rewrite_p(const char *rules, HtmlBackend &backend,
                             const std::string &req_body = "")
{
    std::string conf = std::string(
        "<filter type=\"http_rewrite\">"
        " <request>") + rules +
        "  <content type=\"html\" mime=\"text/html\">"
        "   <within tag=\"p\" attr=\"#text\" rule=\"r\"/>"
        "  </content>"
        " </request>"
        " <response>" + rules +
        "  <content type=\"html\" mime=\"text/html\">"
        "   <within tag=\"p\" attr=\"#text\" rule=\"r\"/>"
        "  </content>"
        " </response>"
        "</filter>";
    mp::RouterChain router;
    mp::filter::HttpRewrite fhr;
    xmlDocPtr doc = xmlParseMemory(conf.c_str(), (int) conf.size());
    BOOST_REQUIRE(doc);
    fhr.configure(xmlDocGetRootElement(doc), true, "");
    xmlFreeDoc(doc);
    router.append(fhr);
    router.append(backend);

    mp::odr odr;
    Z_GDU *gdu = z_get_HTTP_Request_uri(odr, "http://host/page", 0, 0);
    Z_HTTP_Request *hreq = gdu->u.HTTP_Request;
    if (req_body.length())
    {
        hreq->method = odr_strdup(odr, "POST");
        z_HTTP_header_set(odr, &hreq->headers, "Content-Type", "text/html");
        z_HTTP_header_set(odr, &hreq->headers, "Content-Length",
                          mp::util::to_string(req_body.length()).c_str());
        hreq->content_buf = odr_strdup(odr, req_body.c_str());
        hreq->content_len = (int) req_body.length();
    }
    mp::Package pack;
    pack.request() = gdu;
    pack.router(router).move();
    Z_GDU *res = pack.response().get();
    BOOST_REQUIRE(res && res->which == Z_GDU_HTTP_Response);
    Z_HTTP_Response *hres = res->u.HTTP_Response;
    return std::string(hres->content_buf ? hres->content_buf : "",
                       hres->content_len);
}

// A rewritten request body must go on with its own length: the
// request kept its old Content-Length, which http_client would send,
// and the server would take the rest of the body as a new request.
BOOST_AUTO_TEST_CASE( test_filter_rewrite_request_length )
{
    HtmlBackend backend;
    backend.page = "<p>x</p>";
    rewrite_p("<rule name=\"r\"><rewrite from='a' to='aaaa'/></rule>",
              backend, "<p>a</p>");
    BOOST_CHECK_EQUAL(backend.request_body, "<p>aaaa</p>");
    BOOST_CHECK_EQUAL(backend.request_length, "11");
}

// Every pattern used to be searched again after each replacement, to
// the end of the text: quadratic in its length.
BOOST_AUTO_TEST_CASE( test_filter_rewrite_long_text )
{
    yaz_log_init_level(YLOG_FATAL);  // a log line for each replacement
    HtmlBackend backend;
    backend.page = "<p>" + std::string(100000, 'a') + "</p>";
    time_t t0 = time(0);
    std::string body = rewrite_p(
        "<rule name=\"r\"><rewrite from='a' to='b'/>"
        "<rewrite from='never' to='x'/></rule>", backend);
    BOOST_CHECK(time(0) - t0 < 10);
    BOOST_CHECK(body == "<p>" + std::string(100000, 'b') + "</p>");
    yaz_log_init_level(YLOG_DEFAULT_LEVEL);
}

// A pattern with \G or \K matches depending on where the search
// starts, so its match cannot be kept from an earlier search.
BOOST_AUTO_TEST_CASE( test_filter_rewrite_search_relative )
{
    HtmlBackend b1;
    b1.page = "<p>ab</p>";
    BOOST_CHECK_EQUAL(
        rewrite_p("<rule name=\"r\"><rewrite from='a' to='A'/>"
                  "<rewrite from='\\Gb' to='B'/></rule>", b1),
        "<p>AB</p>");
    HtmlBackend b2;
    b2.page = "<p>abc</p>";
    BOOST_CHECK_EQUAL(
        rewrite_p("<rule name=\"r\"><rewrite from='ab' to='X'/>"
                  "<rewrite from='ab\\Kc' to='Y'/></rule>", b2),
        "<p>Xc</p>");
}

// A pattern that matches the empty string must not loop for good.
BOOST_AUTO_TEST_CASE( test_filter_rewrite_empty_match )
{
    HtmlBackend backend;
    backend.page = "<p>xab</p>";
    BOOST_CHECK_EQUAL(
        rewrite_p("<rule name=\"r\"><rewrite from='x*' to='-'/></rule>",
                  backend),
        "<p>--a-b-</p>");
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */

