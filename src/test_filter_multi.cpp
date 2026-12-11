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

#include "filter_multi.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <yaz/pquery.h>
#include <stdio.h>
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
        package.move();
    };
    void configure(const xmlNode* ptr, bool test_only, const char *path) {};
};


// Answers init, and answers scan with three terms before the scan term,
// unique to the backend session, and one term after it.
class FilterScanBackend: public mp::filter::Base {
public:
    void process(mp::Package & package) const {
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_Z3950)
            return;
        mp::odr odr;
        Z_APDU *apdu = gdu->u.z3950;
        if (apdu->which == Z_APDU_initRequest)
        {
            Z_APDU *res = odr.create_initResponse(apdu, 0, 0);
            ODR_MASK_SET(res->u.initResponse->options, Z_Options_scan);
            package.response() = res;
        }
        else if (apdu->which == Z_APDU_scanRequest)
        {
            const int before = 3;
            Z_APDU *res = odr.create_scanResponse(apdu, 0, 0);
            Z_ScanResponse *sr = res->u.scanResponse;
            sr->entries->num_entries = before + 1;
            sr->entries->entries = (Z_Entry **)
                odr_malloc(odr, sizeof(Z_Entry *) * (before + 1));
            for (int i = 0; i <= before; i++)
            {
                char term[40];
                if (i < before)
                    sprintf(term, "b%lu-%d",
                            package.session().id(), before - i);
                else
                    sprintf(term, "c");
                Z_Entry *e = (Z_Entry *) odr_malloc(odr, sizeof(*e));
                Z_TermInfo *t = (Z_TermInfo *) odr_malloc(odr, sizeof(*t));
                memset(t, 0, sizeof(*t));
                t->term = (Z_Term *) odr_malloc(odr, sizeof(*t->term));
                t->term->which = Z_Term_general;
                t->term->u.general = odr_create_Odr_oct(odr, term,
                                                        strlen(term));
                e->which = Z_Entry_termInfo;
                e->u.termInfo = t;
                sr->entries->entries[i] = e;
            }
            sr->positionOfTerm = odr_intdup(odr, before + 1);
            *sr->numberOfEntriesReturned = before + 1;
            package.response() = res;
        }
    };
    void configure(const xmlNode* ptr, bool test_only, const char *path) {};
};

struct ScanResult {
    int num_entries;            // entries in the list
    Odr_int returned;           // numberOfEntriesReturned
    Odr_int position;           // positionOfTerm, or -1 if absent
    bool entries_ok;            // every entry is a term
};

// Init multi with eight backends, then scan. The backends return 24
// distinct terms before the scan term and one after it.
static ScanResult multi_scan(Odr_int number, Odr_int *position)
{
    mp::RouterChain router;
    mp::filter::Multi multi;
    FilterScanBackend backend;
    router.append(multi);
    router.append(backend);

    mp::Session session;
    mp::Package init_pack(session, mp::Origin());
    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_initRequest);
    std::list<std::string> vhosts;
    for (int i = 1; i <= 8; i++)
        vhosts.push_back("target" + mp::util::to_string(i));
    mp::util::set_vhost_otherinfo(&apdu->u.initRequest->otherInfo, odr,
                                  vhosts);
    init_pack.request() = apdu;
    init_pack.router(router).move();

    mp::Package scan_pack(session, mp::Origin());
    apdu = zget_APDU(odr, Z_APDU_scanRequest);
    Z_ScanRequest *req = apdu->u.scanRequest;
    YAZ_PQF_Parser pqf = yaz_pqf_create();
    req->termListAndStartPoint =
        yaz_pqf_scan(pqf, odr, &req->attributeSet, "a");
    yaz_pqf_destroy(pqf);
    static char db[] = "Default";
    static char *dbs[] = { db };
    req->num_databaseNames = 1;
    req->databaseNames = dbs;
    *req->numberOfTermsRequested = number;
    req->preferredPositionInResponse = position;
    scan_pack.request() = apdu;
    scan_pack.router(router).move();

    ScanResult r;
    r.num_entries = -1;
    r.returned = -1;
    r.position = -1;
    r.entries_ok = false;
    Z_GDU *gdu = scan_pack.response().get();
    BOOST_REQUIRE(gdu && gdu->which == Z_GDU_Z3950);
    BOOST_REQUIRE_EQUAL(gdu->u.z3950->which, Z_APDU_scanResponse);
    Z_ScanResponse *res = gdu->u.z3950->u.scanResponse;
    BOOST_REQUIRE(res->entries);
    r.num_entries = res->entries->num_entries;
    r.returned = *res->numberOfEntriesReturned;
    if (res->positionOfTerm)
        r.position = *res->positionOfTerm;
    r.entries_ok = true;
    for (int i = 0; i < r.num_entries; i++)
    {
        Z_Entry *e = res->entries->entries[i];
        if (!e || e->which != Z_Entry_termInfo || !e->u.termInfo->term)
            r.entries_ok = false;
    }
    return r;
}

// preferredPositionInResponse is OPTIONAL; it defaults to 1.
BOOST_AUTO_TEST_CASE( test_filter_multi_scan_no_position )
{
    ScanResult r = multi_scan(5, 0);
    BOOST_CHECK_EQUAL(r.num_entries, 1);  // only the term after
    BOOST_CHECK_EQUAL(r.returned, 1);
    BOOST_CHECK_EQUAL(r.position, 1);
    BOOST_CHECK(r.entries_ok);
}

// The merged terms before the scan term outnumber the terms requested:
// the list must still hold no more than were requested.
BOOST_AUTO_TEST_CASE( test_filter_multi_scan_many_before )
{
    Odr_int position = 100;
    ScanResult r = multi_scan(6, &position);
    BOOST_CHECK_EQUAL(r.num_entries, 6);
    BOOST_CHECK_EQUAL(r.returned, 6);
    BOOST_CHECK_EQUAL(r.position, 7);  // just past the list
    BOOST_CHECK(r.entries_ok);

    // Two terms before and the only merged term after.
    position = 3;
    r = multi_scan(6, &position);
    BOOST_CHECK_EQUAL(r.num_entries, 3);
    BOOST_CHECK_EQUAL(r.position, 3);
    BOOST_CHECK(r.entries_ok);
}

// Counts that do not fit an int, or are negative, are clamped.
BOOST_AUTO_TEST_CASE( test_filter_multi_scan_counts )
{
    Odr_int position = 1;
    ScanResult r = multi_scan((Odr_int) 1 << 40, &position);
    BOOST_CHECK_EQUAL(r.num_entries, 1);  // one merged term after
    BOOST_CHECK(r.entries_ok);

    position = 30;
    r = multi_scan((Odr_int) 1 << 40, &position);
    BOOST_CHECK_EQUAL(r.num_entries, 25);  // 24 before + 1 after
    BOOST_CHECK_EQUAL(r.position, 25);
    BOOST_CHECK(r.entries_ok);

    r = multi_scan(-1, &position);
    BOOST_CHECK_EQUAL(r.num_entries, 0);
    BOOST_CHECK(r.entries_ok);
}

BOOST_AUTO_TEST_CASE( test_filter_multi_1 )
{
    try
    {
        mp::filter::Multi lf;
    }
    catch ( ... ) {
        BOOST_CHECK (false);
    }
}

BOOST_AUTO_TEST_CASE( test_filter_multi_2 )
{
    try
    {
        mp::RouterChain router;

        mp::filter::Multi multi;
        FilterBounceInit bounce;

        router.append(multi);
        router.append(bounce);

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

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */

