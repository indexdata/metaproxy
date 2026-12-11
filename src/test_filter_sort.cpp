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
#include <string.h>
#include <string>

#include "filter_sort.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <yaz/diagbib1.h>
#include <yaz/oid_db.h>
#include <yaz/proto.h>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

// Backend: a search gives 5 XML records <r><k>K</k></r> with K in the
// order of keys. A present gives diagnostic 13, so a test can tell a
// present that was passed on from one the sort filter answered.
class FilterBackend: public mp::filter::Base {
public:
    bool no_direct_reference;
    mutable int presents;
    FilterBackend() : no_direct_reference(false), presents(0) {}
    void process(mp::Package &package) const {
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_Z3950)
            return;
        mp::odr odr;
        Z_APDU *apdu = gdu->u.z3950;
        if (apdu->which == Z_APDU_initRequest)
            package.response() = odr.create_initResponse(apdu, 0, 0);
        else if (apdu->which == Z_APDU_searchRequest)
        {
            static const char *keys = "31524";
            int n = strlen(keys);
            Z_APDU *res = odr.create_searchResponse(apdu, 0, 0);
            Z_SearchResponse *sr = res->u.searchResponse;
            *sr->resultCount = n;
            *sr->numberOfRecordsReturned = n;
            Z_NamePlusRecordList *nprl = (Z_NamePlusRecordList *)
                odr_malloc(odr, sizeof(*nprl));
            nprl->num_records = n;
            nprl->records = (Z_NamePlusRecord **)
                odr_malloc(odr, n * sizeof(*nprl->records));
            for (int i = 0; i < n; i++)
            {
                char buf[40];
                sprintf(buf, "<r><k>%c</k></r>", keys[i]);
                Z_NamePlusRecord *npr = (Z_NamePlusRecord *)
                    odr_malloc(odr, sizeof(*npr));
                npr->databaseName = 0;
                npr->which = Z_NamePlusRecord_databaseRecord;
                npr->u.databaseRecord = z_ext_record_oid(
                    odr, yaz_oid_recsyn_xml, buf, strlen(buf));
                if (no_direct_reference && i == 2)
                    npr->u.databaseRecord->direct_reference = 0;
                nprl->records[i] = npr;
            }
            sr->records = (Z_Records *) odr_malloc(odr, sizeof(Z_Records));
            sr->records->which = Z_Records_DBOSD;
            sr->records->u.databaseOrSurDiagnostics = nprl;
            package.response() = res;
        }
        else if (apdu->which == Z_APDU_presentRequest)
        {
            presents++;
            package.response() = odr.create_presentResponse(
                apdu, YAZ_BIB1_PRESENT_REQUEST_OUT_OF_RANGE, 0);
        }
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
};

struct Chain {
    mp::RouterChain router;
    mp::filter::Sort sort;
    FilterBackend backend;
    mp::Session session;
    Chain(bool no_direct_reference) {
        const char *conf =
            "<filter type=\"sort\"><sort xpath=\"/r/k\" prefetch=\"5\"/>"
            "</filter>";
        xmlDocPtr doc = xmlParseMemory(conf, strlen(conf));
        BOOST_REQUIRE(doc);
        sort.configure(xmlDocGetRootElement(doc), false, 0);
        xmlFreeDoc(doc);
        backend.no_direct_reference = no_direct_reference;
        router.append(sort);
        router.append(backend);
    }
    ~Chain() {
        mp::Package pack;
        pack.session() = session;
        pack.session().close();
        pack.router(router).move();
    }
    Z_GDU *send(Z_APDU *apdu, mp::Package &pack) {
        pack.session() = session;
        pack.request() = apdu;
        pack.router(router).move();
        return pack.response().get();
    }
};

// The keys of the records, in order, or "?" for a record without
// XML content.
static std::string keys(Z_Records *records)
{
    std::string s;
    if (!records || records->which != Z_Records_DBOSD)
        return "none";
    Z_NamePlusRecordList *nprl = records->u.databaseOrSurDiagnostics;
    for (int i = 0; i < nprl->num_records; i++)
    {
        Z_NamePlusRecord *npr = nprl->records[i];
        if (!npr || npr->which != Z_NamePlusRecord_databaseRecord ||
            npr->u.databaseRecord->which != Z_External_octet)
        {
            s += "?";
            continue;
        }
        Odr_oct *oct = npr->u.databaseRecord->u.octet_aligned;
        std::string rec((const char *) oct->buf, oct->len);
        size_t p = rec.find("<k>");
        s += p == std::string::npos ? '?' : rec[p + 3];
    }
    return s;
}

static std::string search(Chain &c)
{
    mp::odr odr;
    mp::Package init;
    c.send(zget_APDU(odr, Z_APDU_initRequest), init);

    Z_APDU *apdu = zget_APDU(odr, Z_APDU_searchRequest);
    mp::util::pqf(odr, apdu, "x");
    apdu->u.searchRequest->num_databaseNames = 1;
    apdu->u.searchRequest->databaseNames = (char **)
        odr_malloc(odr, sizeof(char *));
    apdu->u.searchRequest->databaseNames[0] = odr_strdup(odr, "Default");
    mp::Package pack;
    Z_GDU *gdu = c.send(apdu, pack);
    BOOST_REQUIRE(gdu && gdu->which == Z_GDU_Z3950 &&
                  gdu->u.z3950->which == Z_APDU_searchResponse);
    return keys(gdu->u.z3950->u.searchResponse->records);
}

// Returns the keys of the records, or "diag" for diagnostic 13 from
// the backend.
static std::string present(Chain &c, Odr_int start, Odr_int count)
{
    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_presentRequest);
    *apdu->u.presentRequest->resultSetStartPoint = start;
    *apdu->u.presentRequest->numberOfRecordsRequested = count;
    mp::Package pack;
    Z_GDU *gdu = c.send(apdu, pack);
    BOOST_REQUIRE(gdu && gdu->which == Z_GDU_Z3950 &&
                  gdu->u.z3950->which == Z_APDU_presentResponse);
    Z_Records *records = gdu->u.z3950->u.presentResponse->records;
    if (records && records->which == Z_Records_NSD &&
        *records->u.nonSurrogateDiagnostic->condition ==
        YAZ_BIB1_PRESENT_REQUEST_OUT_OF_RANGE)
        return "diag";
    return keys(records);
}

BOOST_AUTO_TEST_CASE( test_filter_sort_present )
{
    Chain c(false);
    BOOST_CHECK_EQUAL(search(c), "12345");
    BOOST_CHECK_EQUAL(present(c, 2, 3), "234");
    BOOST_CHECK_EQUAL(present(c, 1, 5), "12345");
    BOOST_CHECK_EQUAL(c.backend.presents, 0);
}

// A present outside the sorted records goes to the backend.
BOOST_AUTO_TEST_CASE( test_filter_sort_present_range )
{
    Chain c(false);
    BOOST_CHECK_EQUAL(search(c), "12345");
    BOOST_CHECK_EQUAL(present(c, 0, 1), "diag");
    BOOST_CHECK_EQUAL(present(c, -3, 2), "diag");
    BOOST_CHECK_EQUAL(present(c, 1, -1), "diag");
    BOOST_CHECK_EQUAL(present(c, 1, 0), "diag");
    BOOST_CHECK_EQUAL(present(c, 4, 3), "diag");
    BOOST_CHECK_EQUAL(present(c, 6, 1), "diag");
    BOOST_CHECK_EQUAL(present(c, ((Odr_int) 1 << 62), (Odr_int) 1 << 62),
                      "diag");
    BOOST_CHECK_EQUAL(present(c, 2, ((Odr_int) 1 << 32) + 1), "diag");
    BOOST_CHECK_EQUAL(c.backend.presents, 8);
}

// A record without a direct reference has no sort key; the search
// must still work.
BOOST_AUTO_TEST_CASE( test_filter_sort_no_direct_reference )
{
    Chain c(true);
    std::string k = search(c);
    BOOST_CHECK_EQUAL(k.length(), 5);
    BOOST_CHECK_EQUAL(present(c, 1, 5), k);
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */
