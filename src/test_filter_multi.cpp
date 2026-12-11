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
#include <yaz/diagbib1.h>
#include <yaz/oid_db.h>
#include <boost/thread/mutex.hpp>
#include <libxml/parser.h>
#include <map>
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

// A backend that answers as target "a" or "b", by the vhost of its init
// request. Searches find 5 records. How b answers a present, and how
// both answer a search, is set by the mode.
class FilterTwoTargets: public mp::filter::Base {
public:
    enum Mode { Normal, EmptyDiagnostics, PresentNoResponse,
                PresentWrongType };
    FilterTwoTargets(Mode mode) : m_mode(mode) {}
    void process(mp::Package &package) const {
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_Z3950)
            return;
        mp::odr odr;
        Z_APDU *apdu = gdu->u.z3950;
        std::string target = get_target(package, apdu);
        if (apdu->which == Z_APDU_initRequest)
            package.response() = odr.create_initResponse(apdu, 0, 0);
        else if (apdu->which == Z_APDU_searchRequest)
        {
            Z_APDU *res = odr.create_searchResponse(apdu, 0, 0);
            *res->u.searchResponse->resultCount = 5;
            if (m_mode == EmptyDiagnostics)
            {
                Z_Records *recs = (Z_Records *)
                    odr_malloc(odr, sizeof(*recs));
                recs->which = Z_Records_multipleNSD;
                recs->u.multipleNonSurDiagnostics = (Z_DiagRecs *)
                    odr_malloc(odr, sizeof(Z_DiagRecs));
                // Not NULL, as YAZ decodes it, or it is not encoded
                recs->u.multipleNonSurDiagnostics->num_diagRecs = 0;
                recs->u.multipleNonSurDiagnostics->diagRecs = (Z_DiagRec **)
                    odr_malloc(odr, sizeof(Z_DiagRec *));
                res->u.searchResponse->records = recs;
                *res->u.searchResponse->searchStatus = 0;
            }
            package.response() = res;
        }
        else if (apdu->which == Z_APDU_presentRequest)
        {
            if (target == "b" && m_mode == PresentNoResponse)
                return;
            if (target == "b" && m_mode == PresentWrongType)
            {
                package.response() = odr.create_searchResponse(apdu, 0, 0);
                return;
            }
            Z_PresentRequest *req = apdu->u.presentRequest;
            int start = (int) *req->resultSetStartPoint;
            int n = (int) *req->numberOfRecordsRequested;
            Z_APDU *res = odr.create_presentResponse(apdu, 0, 0);
            Z_Records *recs = (Z_Records *) odr_malloc(odr, sizeof(*recs));
            recs->which = Z_Records_DBOSD;
            Z_NamePlusRecordList *l = (Z_NamePlusRecordList *)
                odr_malloc(odr, sizeof(*l));
            recs->u.databaseOrSurDiagnostics = l;
            l->num_records = n;
            l->records = (Z_NamePlusRecord **)
                odr_malloc(odr, sizeof(*l->records) * (n + 1));
            for (int i = 0; i < n; i++)
            {
                std::string xml = "<r>" + target
                    + mp::util::to_string(start + i) + "</r>";
                Z_External *ext = (Z_External *)
                    odr_malloc(odr, sizeof(*ext));
                memset(ext, 0, sizeof(*ext));
                ext->direct_reference = odr_oiddup(odr, yaz_oid_recsyn_xml);
                ext->which = Z_External_octet;
                ext->u.octet_aligned = odr_create_Odr_oct(
                    odr, xml.c_str(), xml.length());
                l->records[i] = (Z_NamePlusRecord *)
                    odr_malloc(odr, sizeof(Z_NamePlusRecord));
                l->records[i]->databaseName = 0;
                l->records[i]->which = Z_NamePlusRecord_databaseRecord;
                l->records[i]->u.databaseRecord = ext;
            }
            res->u.presentResponse->records = recs;
            *res->u.presentResponse->numberOfRecordsReturned = n;
            package.response() = res;
        }
    }
    void configure(const xmlNode* ptr, bool test_only, const char *path) {}
private:
    // Multi runs its backends in threads of their own.
    std::string get_target(mp::Package &package, Z_APDU *apdu) const {
        boost::mutex::scoped_lock lock(m_mutex);
        if (apdu->which == Z_APDU_initRequest)
        {
            std::list<std::string> vhosts;
            mp::util::get_vhost_otherinfo(apdu->u.initRequest->otherInfo,
                                          vhosts);
            if (vhosts.size())
                m_targets[package.session().id()] = vhosts.front();
        }
        return m_targets[package.session().id()];
    }
    Mode m_mode;
    mutable boost::mutex m_mutex;
    mutable std::map<unsigned long, std::string> m_targets;
};

// Inits multi for targets a and b and searches; with present_count > 0
// it then presents that many records. With first_next, it stores the
// nextResultSetPosition of that present there, and presents
// present_count records again from that position. Returns the
// response to the last request; it lives as long as the given package.
static Z_APDU *multi_search_present(FilterTwoTargets::Mode mode,
                                    bool hide_errors, int present_count,
                                    mp::Package &last,
                                    Odr_int *first_next = 0)
{
    mp::RouterChain router;
    mp::filter::Multi multi;
    if (hide_errors)
    {
        const char *conf = "<filter><hideerrors/></filter>";
        xmlDoc *doc = xmlParseMemory(conf, strlen(conf));
        multi.configure(xmlDocGetRootElement(doc), true, 0);
        xmlFreeDoc(doc);
    }
    FilterTwoTargets backend(mode);
    router.append(multi);
    router.append(backend);

    mp::odr odr;
    mp::Package init_pack(last.session(), mp::Origin());
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_initRequest);
    std::list<std::string> vhosts;
    vhosts.push_back("a");
    vhosts.push_back("b");
    mp::util::set_vhost_otherinfo(&apdu->u.initRequest->otherInfo, odr,
                                  vhosts);
    init_pack.request() = apdu;
    init_pack.router(router).move();

    mp::Package search_pack(last.session(), mp::Origin());
    apdu = zget_APDU(odr, Z_APDU_searchRequest);
    Z_SearchRequest *sreq = apdu->u.searchRequest;
    static char db[] = "Default";
    static char *dbs[] = { db };
    sreq->num_databaseNames = 1;
    sreq->databaseNames = dbs;
    sreq->query = (Z_Query *) odr_malloc(odr, sizeof(Z_Query));
    sreq->query->which = Z_Query_type_1;
    YAZ_PQF_Parser pqf = yaz_pqf_create();
    sreq->query->u.type_1 = yaz_pqf_parse(pqf, odr, "x");
    yaz_pqf_destroy(pqf);
    if (present_count == 0)
    {
        last.request() = apdu;
        last.router(router).move();
    }
    else
    {
        search_pack.request() = apdu;
        search_pack.router(router).move();

        apdu = zget_APDU(odr, Z_APDU_presentRequest);
        *apdu->u.presentRequest->resultSetStartPoint = 1;
        *apdu->u.presentRequest->numberOfRecordsRequested = present_count;
        if (first_next)
        {
            mp::Package present_pack(last.session(), mp::Origin());
            present_pack.request() = apdu;
            present_pack.router(router).move();
            Z_GDU *gdu = present_pack.response().get();
            if (!gdu || gdu->which != Z_GDU_Z3950 ||
                gdu->u.z3950->which != Z_APDU_presentResponse)
                return 0;
            *first_next =
                *gdu->u.z3950->u.presentResponse->nextResultSetPosition;
            apdu = zget_APDU(odr, Z_APDU_presentRequest);
            *apdu->u.presentRequest->resultSetStartPoint = *first_next;
            *apdu->u.presentRequest->numberOfRecordsRequested =
                present_count;
        }
        last.request() = apdu;
        last.router(router).move();
    }
    Z_GDU *gdu = last.response().get();
    if (!gdu || gdu->which != Z_GDU_Z3950)
        return 0;
    return gdu->u.z3950;
}

// A backend may send an empty multipleNonSurDiagnostics list; multi
// must still make a well-formed diagnostic of it.
BOOST_AUTO_TEST_CASE( test_filter_multi_empty_diagnostics )
{
    mp::Package last;
    Z_APDU *apdu = multi_search_present(FilterTwoTargets::EmptyDiagnostics,
                                        false, 0, last);
    BOOST_REQUIRE(apdu && apdu->which == Z_APDU_searchResponse);
    Z_Records *recs = apdu->u.searchResponse->records;
    BOOST_REQUIRE(recs);
    BOOST_REQUIRE_EQUAL(recs->which, Z_Records_multipleNSD);
    Z_DiagRecs *dr = recs->u.multipleNonSurDiagnostics;
    BOOST_REQUIRE_EQUAL(dr->num_diagRecs, 2);  // one per target
    for (int i = 0; i < dr->num_diagRecs; i++)
    {
        BOOST_REQUIRE_EQUAL(dr->diagRecs[i]->which, Z_DiagRec_defaultFormat);
        BOOST_CHECK_EQUAL(*dr->diagRecs[i]->u.defaultFormat->condition,
                          YAZ_BIB1_UNSPECIFIED_ERROR);
    }
}

// Checks a present response to a present of 4 records from merged
// position start that holds the records of target a only, as with
// hideerrors when target b fails. Round robin merges a1 b1 a2 b2 ...
static void check_only_a(Z_APDU *apdu, int start = 1)
{
    BOOST_REQUIRE(apdu && apdu->which == Z_APDU_presentResponse);
    Z_PresentResponse *res = apdu->u.presentResponse;
    Z_Records *recs = res->records;
    BOOST_REQUIRE(recs && recs->which == Z_Records_DBOSD);
    Z_NamePlusRecordList *l = recs->u.databaseOrSurDiagnostics;
    BOOST_REQUIRE_EQUAL(l->num_records, 2);
    for (int i = 0; i < l->num_records; i++)
    {
        BOOST_CHECK_EQUAL(std::string(l->records[i]->databaseName), "a");
        Odr_oct *oct = l->records[i]->u.databaseRecord->u.octet_aligned;
        BOOST_CHECK_EQUAL(std::string((const char *) oct->buf, oct->len),
                          "<r>a" + mp::util::to_string((start + 1) / 2 + i)
                          + "</r>");
    }
    // the positions of b's records are passed over too
    BOOST_CHECK_EQUAL(*res->nextResultSetPosition, start + 4);
}

BOOST_AUTO_TEST_CASE( test_filter_multi_present )
{
    mp::Package last;
    Z_APDU *apdu = multi_search_present(FilterTwoTargets::Normal,
                                        true, 4, last);
    BOOST_REQUIRE(apdu && apdu->which == Z_APDU_presentResponse);
    Z_Records *recs = apdu->u.presentResponse->records;
    BOOST_REQUIRE(recs && recs->which == Z_Records_DBOSD);
    BOOST_CHECK_EQUAL(recs->u.databaseOrSurDiagnostics->num_records, 4);
}

// With hideerrors, a target that does not answer a present, or answers
// it with another APDU, is left out.
BOOST_AUTO_TEST_CASE( test_filter_multi_present_no_response )
{
    mp::Package last;
    check_only_a(multi_search_present(FilterTwoTargets::PresentNoResponse,
                                      true, 4, last));
}

BOOST_AUTO_TEST_CASE( test_filter_multi_present_wrong_type )
{
    mp::Package last;
    check_only_a(multi_search_present(FilterTwoTargets::PresentWrongType,
                                      true, 4, last));
}

// A present that continues at nextResultSetPosition gets the next
// records of a, not those it already got.
BOOST_AUTO_TEST_CASE( test_filter_multi_present_continue )
{
    mp::Package last;
    Odr_int next = 0;
    Z_APDU *apdu = multi_search_present(FilterTwoTargets::PresentNoResponse,
                                        true, 4, last, &next);
    BOOST_CHECK_EQUAL(next, 5);
    check_only_a(apdu, 5);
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

