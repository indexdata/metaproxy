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

#include "filter_cql_rpn.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <yaz/diagbib1.h>
#include <yaz/oid_db.h>
#include <libxml/parser.h>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

// Backend: answers a search, and records the query type it got and,
// for CQL, the query.
class FilterBackend: public mp::filter::Base {
public:
    mutable int searches;
    mutable int query_type;
    mutable std::string cql;
    FilterBackend() : searches(0), query_type(-1) {}
    void process(mp::Package &package) const {
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_Z3950 ||
            gdu->u.z3950->which != Z_APDU_searchRequest)
            return;
        searches++;
        Z_Query *q = gdu->u.z3950->u.searchRequest->query;
        query_type = q->which;
        if (q->which == Z_Query_type_104 &&
            q->u.type_104->which == Z_External_CQL)
            cql = q->u.type_104->u.cql;
        mp::odr odr;
        package.response() = odr.create_searchResponse(gdu->u.z3950, 0, 0);
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
};

struct CqlRpnChain {
    mp::RouterChain router;
    mp::filter::CQLtoRPN cql_rpn;
    FilterBackend backend;
    CqlRpnChain(bool reverse) {
        std::string conf = std::string("<filter type=\"cql_rpn\">")
            + "<conversion key=\"set.cql\""
            + (reverse ? " reverse=\"true\"" : "")
            + ">info:srw/cql-context-set/1/cql-v1.1</conversion>"
            "<conversion key=\"index.cql.serverChoice\">1=1016</conversion>"
            "<conversion key=\"relation.eq\">2=3</conversion>"
            "<conversion key=\"structure.*\">4=1</conversion>"
            "<conversion key=\"position.any\">3=3</conversion>"
            "</filter>";
        xmlDocPtr doc = xmlParseMemory(conf.c_str(), (int) conf.size());
        BOOST_REQUIRE(doc);
        cql_rpn.configure(xmlDocGetRootElement(doc), false, 0);
        xmlFreeDoc(doc);
        router.append(cql_rpn);
        router.append(backend);
    }
    // Sends a search; returns the diagnostic of the response, or 0.
    int search(Z_Query *query) {
        mp::odr odr;
        Z_APDU *apdu = zget_APDU(odr, Z_APDU_searchRequest);
        Z_SearchRequest *sr = apdu->u.searchRequest;
        sr->query = query;
        sr->num_databaseNames = 1;
        sr->databaseNames = (char **) odr_malloc(odr, sizeof(char *));
        sr->databaseNames[0] = odr_strdup(odr, "Default");
        mp::Package pack;
        pack.request() = apdu;
        pack.router(router).move();
        Z_GDU *gdu = pack.response().get();
        BOOST_REQUIRE(gdu && gdu->which == Z_GDU_Z3950 &&
                      gdu->u.z3950->which == Z_APDU_searchResponse);
        Z_Records *recs = gdu->u.z3950->u.searchResponse->records;
        if (!recs)
            return 0;
        BOOST_REQUIRE(recs->which == Z_Records_NSD);
        return (int) *recs->u.nonSurrogateDiagnostic->condition;
    }
    int search_pqf(const char *pqf) {
        mp::odr odr;
        Z_APDU *apdu = zget_APDU(odr, Z_APDU_searchRequest);
        BOOST_REQUIRE(mp::util::pqf(odr, apdu, pqf));
        return search(apdu->u.searchRequest->query);
    }
    int search_cql(const char *cql) {
        mp::odr odr;
        Z_Query *query = (Z_Query *) odr_malloc(odr, sizeof(*query));
        Z_External *ext = (Z_External *) odr_malloc(odr, sizeof(*ext));
        ext->direct_reference = odr_oiddup(odr, yaz_oid_userinfo_cql);
        ext->indirect_reference = 0;
        ext->descriptor = 0;
        ext->which = Z_External_CQL;
        ext->u.cql = odr_strdup(odr, cql);
        query->which = Z_Query_type_104;
        query->u.type_104 = ext;
        return search(query);
    }
};

BOOST_AUTO_TEST_CASE( test_filter_cql_rpn_forward )
{
    CqlRpnChain c(false);
    BOOST_CHECK_EQUAL(c.search_cql("x"), 0);
    BOOST_CHECK_EQUAL(c.backend.query_type, Z_Query_type_1);
}

BOOST_AUTO_TEST_CASE( test_filter_cql_rpn_reverse )
{
    CqlRpnChain c(true);
    BOOST_CHECK_EQUAL(c.search_pqf("@attr 1=1016 x"), 0);
    BOOST_CHECK_EQUAL(c.backend.query_type, Z_Query_type_104);
    BOOST_CHECK_EQUAL(c.backend.cql, "x");
}

// An RPN query that cannot be converted gets a diagnostic. The buffer
// for the CQL used to be leaked then; leak checking finds that.
BOOST_AUTO_TEST_CASE( test_filter_cql_rpn_reverse_fails )
{
    CqlRpnChain c(true);
    BOOST_CHECK_EQUAL(c.search_pqf("@set s1"),
                      YAZ_BIB1_RESULT_SET_UNSUPP_AS_A_SEARCH_TERM);
    BOOST_CHECK_EQUAL(c.backend.searches, 0);
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */
