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
#include "filter_http_file.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(d, m) _mkdir(d)
#define rmdir(d) _rmdir(d)
#else
#include <unistd.h>
#endif
#include <libxml/parser.h>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

// Used by a global fixture, outside any test case, so no BOOST_ checks:
// if a file is missing, the tests that need it fail.
static void write_file(const char *fname, const char *content)
{
    FILE *f = fopen(fname, "wb");
    if (!f)
    {
        perror(fname);
        return;
    }
    fputs(content, f);
    fclose(f);
}

// http_file_test/root/a.txt         served by both areas
// http_file_test/root-private/s.txt  a sibling of the document root
// http_file_test/secret.txt          outside the document root
// The tree exists while the tests run; clean-local in Makefile.am
// removes it if a test run ends early.
struct Tree
{
    Tree()
    {
        mkdir("http_file_test", 0755);
        mkdir("http_file_test/root", 0755);
        mkdir("http_file_test/root-private", 0755);
        write_file("http_file_test/root/a.txt", "PUBLIC");
        write_file("http_file_test/root-private/s.txt", "SECRET");
        write_file("http_file_test/secret.txt", "SECRET");
    }
    ~Tree()
    {
        remove("http_file_test/root/a.txt");
        remove("http_file_test/root-private/s.txt");
        remove("http_file_test/secret.txt");
        rmdir("http_file_test/root");
        rmdir("http_file_test/root-private");
        rmdir("http_file_test");
    }
};
BOOST_GLOBAL_FIXTURE(Tree);

// Returns the body of a 200 response to GET path, or "" if there is no
// such response.
static std::string get(const char *path)
{
    mp::RouterChain router;
    mp::filter::HttpFile filter;
    // The /etc area has a document root ending in "." like the
    // examples' "."; the /res area has no trailing slash.
    const char *conf =
        "<filter xmlns='http://indexdata.com/metaproxy'>"
        "<area><documentroot>http_file_test/root/.</documentroot>"
        "<prefix>/etc</prefix></area>"
        "<area><documentroot>http_file_test/root</documentroot>"
        "<prefix>/res</prefix></area>"
        "</filter>";
    xmlDoc *doc = xmlParseMemory(conf, strlen(conf));
    BOOST_REQUIRE(doc);
    filter.configure(xmlDocGetRootElement(doc), true, 0);
    xmlFreeDoc(doc);
    router.append(filter);

    mp::odr odr;
    Z_GDU *req = z_get_HTTP_Request_host_path(odr, "localhost", path);
    req->u.HTTP_Request->method = odr_strdup(odr, "GET");
    mp::Package pack;
    pack.request() = req;
    pack.router(router).move();

    Z_GDU *gdu = pack.response().get();
    if (!gdu || gdu->which != Z_GDU_HTTP_Response ||
        gdu->u.HTTP_Response->code != 200)
        return "";
    return std::string(gdu->u.HTTP_Response->content_buf,
                       gdu->u.HTTP_Response->content_len);
}

BOOST_AUTO_TEST_CASE( test_filter_http_file_serve )
{
    BOOST_CHECK_EQUAL(get("/etc/a.txt"), "PUBLIC");
    BOOST_CHECK_EQUAL(get("/res/a.txt"), "PUBLIC");
    BOOST_CHECK_EQUAL(get("/etc/a.txt?x=1"), "PUBLIC");
}

// A prefix matches only whole path segments.
BOOST_AUTO_TEST_CASE( test_filter_http_file_prefix_segment )
{
    // root/. + ./secret.txt would be root/../secret.txt
    BOOST_CHECK_EQUAL(get("/etc./secret.txt"), "");
    BOOST_CHECK_EQUAL(get("/etc%2e/secret.txt"), "");
    // root + -private/s.txt would be root-private/s.txt
    BOOST_CHECK_EQUAL(get("/res-private/s.txt"), "");
}

BOOST_AUTO_TEST_CASE( test_filter_http_file_dotdot )
{
    BOOST_CHECK_EQUAL(get("/etc/../secret.txt"), "");
    BOOST_CHECK_EQUAL(get("/etc/%2e%2e/secret.txt"), "");
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */
