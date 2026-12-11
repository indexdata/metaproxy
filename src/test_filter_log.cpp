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
#include <stdio.h>

#include "filter_log.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <yaz/pquery.h>
#include <libxml/parser.h>
#include <string.h>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

class FilterBounceInit: public mp::filter::Base {
public:
    void process(mp::Package & package) const {

        if (package.session().is_closed())
        {
            // std::cout << "Got Close.\n";
        }

        Z_GDU *gdu = package.request().get();
        if (gdu && gdu->which == Z_GDU_Z3950)
        {
            // std::cout << "Got PDU. Sending init response\n";
            mp::odr odr;
            Z_APDU *apdu = odr.create_initResponse(gdu->u.z3950, 0, 0);
            package.response() = apdu;
        }
        return package.move();
    };
    void configure(const xmlNode* ptr, bool test_only, const char *path) {};
};


BOOST_AUTO_TEST_CASE( test_filter_log_1 )
{
    try
    {
        mp::filter::Log lf;
    }
    catch ( ... ) {
        BOOST_CHECK (false);
    }
}

BOOST_AUTO_TEST_CASE( test_filter_log_2 )
{
    try
    {
        mp::RouterChain router;

        mp::filter::Log lf;
        FilterBounceInit bf;

        router.append(lf);
        router.append(bf);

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
        if (z_gdu) {
            BOOST_CHECK_EQUAL(z_gdu->which, Z_GDU_Z3950);
            BOOST_CHECK_EQUAL(z_gdu->u.z3950->which, Z_APDU_initResponse);
        }
    }
    catch ( ... ) {
        BOOST_CHECK (false);
    }
}

// Answers a sort request with a sort response and anything else
// with nothing.
class FilterSortBackend: public mp::filter::Base {
public:
    void process(mp::Package & package) const {
        Z_GDU *gdu = package.request().get();
        if (gdu && gdu->which == Z_GDU_Z3950 &&
            gdu->u.z3950->which == Z_APDU_sortRequest)
        {
            mp::odr odr;
            Z_APDU *apdu = zget_APDU(odr, Z_APDU_sortResponse);
            *apdu->u.sortResponse->sortStatus = Z_SortResponse_success;
            package.response() = apdu;
        }
    };
    void configure(const xmlNode* ptr, bool test_only, const char *path) {};
};

// Answers a search with an empty multipleNonSurDiagnostics list, which
// is valid on the wire.
class FilterEmptyDiagnostics: public mp::filter::Base {
public:
    void process(mp::Package & package) const {
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_Z3950 ||
            gdu->u.z3950->which != Z_APDU_searchRequest)
            return;
        mp::odr odr;
        Z_APDU *res = odr.create_searchResponse(gdu->u.z3950, 0, 0);
        Z_Records *recs = (Z_Records *) odr_malloc(odr, sizeof(*recs));
        recs->which = Z_Records_multipleNSD;
        recs->u.multipleNonSurDiagnostics = (Z_DiagRecs *)
            odr_malloc(odr, sizeof(Z_DiagRecs));
        recs->u.multipleNonSurDiagnostics->num_diagRecs = 0;
        recs->u.multipleNonSurDiagnostics->diagRecs = (Z_DiagRec **)
            odr_malloc(odr, sizeof(Z_DiagRec *));
        res->u.searchResponse->records = recs;
        *res->u.searchResponse->searchStatus = 0;
        package.response() = res;
    };
    void configure(const xmlNode* ptr, bool test_only, const char *path) {};
};

// Sends apdu through a log filter, with one-line logging to a file,
// and returns what was logged. The filter keeps its files open for
// good, so each call uses a file of its own.
static std::string log_1line(Z_APDU *apdu)
{
    static int no = 0;
    char log_fname[40];
    sprintf(log_fname, "test_filter_log_%d.log", ++no);
    std::string conf = std::string("<filter type=\"log\">"
                                   "<filename>") + log_fname +
        "</filename><category line=\"true\" access=\"false\"/></filter>";
    xmlDocPtr doc = xmlParseMemory(conf.c_str(), (int) conf.size());
    BOOST_REQUIRE(doc);

    remove(log_fname);
    {
        mp::RouterChain router;
        mp::filter::Log lf;
        FilterSortBackend bf;

        lf.configure(xmlDocGetRootElement(doc), false, 0);
        router.append(lf);
        router.append(bf);

        mp::Package pack;
        pack.request() = apdu;
        pack.router(router).move();
    }
    xmlFreeDoc(doc);

    std::string logged;
    FILE *f = fopen(log_fname, "r");
    BOOST_REQUIRE(f);
    char buf[512];
    while (fgets(buf, sizeof(buf), f))
        logged += buf;
    fclose(f);
    remove(log_fname);
    return logged;
}

// The sort line used to read the request out of the response.
BOOST_AUTO_TEST_CASE( test_filter_log_sort )
{
    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_sortRequest);
    Z_SortRequest *req = apdu->u.sortRequest;
    req->num_inputResultSetNames = 2;
    req->inputResultSetNames = (Z_InternationalString **)
        odr_malloc(odr, 2 * sizeof(*req->inputResultSetNames));
    req->inputResultSetNames[0] = odr_strdup(odr, "a");
    req->inputResultSetNames[1] = odr_strdup(odr, "b");
    req->sortedResultSetName = odr_strdup(odr, "c");
    // encodes only if not NULL
    req->sortSequence = (Z_SortKeySpecList *)
        odr_malloc(odr, sizeof(*req->sortSequence));
    req->sortSequence->num_specs = 0;
    req->sortSequence->specs = (Z_SortKeySpec **)
        odr_malloc(odr, sizeof(*req->sortSequence->specs));

    std::string logged = log_1line(apdu);
    BOOST_CHECK_MESSAGE(logged.find(" sort OK - (a+b)->c") !=
                        std::string::npos, logged);
}

// A client may send a response APDU as a request. That reaches the
// default case, which used to dereference the missing response.
BOOST_AUTO_TEST_CASE( test_filter_log_no_response )
{
    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_initResponse);

    std::string logged = log_1line(apdu);
    char expect[40];
    sprintf(expect, " REQ=%d RES=?", Z_APDU_initResponse);
    BOOST_CHECK_MESSAGE(logged.find(expect) != std::string::npos, logged);
}

// The one-line log of a search response with no diagnostics in its
// diagnostic list.
BOOST_AUTO_TEST_CASE( test_filter_log_empty_diagnostics )
{
    mp::RouterChain router;
    mp::filter::Log lf;
    const char *conf = "<filter><category line=\"true\"/></filter>";
    xmlDoc *doc = xmlParseMemory(conf, strlen(conf));
    BOOST_REQUIRE(doc);
    lf.configure(xmlDocGetRootElement(doc), true, 0);
    xmlFreeDoc(doc);
    FilterEmptyDiagnostics bf;
    router.append(lf);
    router.append(bf);

    mp::Package pack;
    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_searchRequest);
    Z_SearchRequest *req = apdu->u.searchRequest;
    static char db[] = "Default";
    static char *dbs[] = { db };
    req->num_databaseNames = 1;
    req->databaseNames = dbs;
    req->query = (Z_Query *) odr_malloc(odr, sizeof(Z_Query));
    req->query->which = Z_Query_type_1;
    YAZ_PQF_Parser pqf = yaz_pqf_create();
    req->query->u.type_1 = yaz_pqf_parse(pqf, odr, "x");
    yaz_pqf_destroy(pqf);
    pack.request() = apdu;
    pack.router(router).move();

    Z_GDU *gdu = pack.response().get();
    BOOST_REQUIRE(gdu && gdu->which == Z_GDU_Z3950);
    BOOST_CHECK_EQUAL(gdu->u.z3950->which, Z_APDU_searchResponse);
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */

