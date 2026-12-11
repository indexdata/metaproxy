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
#include "filter_present_chunk.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <stdio.h>
#include <string.h>
#include <yaz/oid_db.h>
#include <libxml/parser.h>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

// Backend with a result set of 10 records. It answers each present with
// the records in range, or as the mode says, and counts the presents.
class PresentBackend : public mp::filter::Base {
public:
    enum Mode { Exact, More, None };
    PresentBackend(Mode mode) : m_mode(mode), m_presents(0) {}
    void process(mp::Package &package) const
    {
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_Z3950 ||
            gdu->u.z3950->which != Z_APDU_presentRequest)
            return;
        m_presents++;
        Z_APDU *apdu = gdu->u.z3950;
        Odr_int start = *apdu->u.presentRequest->resultSetStartPoint;
        Odr_int n = *apdu->u.presentRequest->numberOfRecordsRequested;
        if (n > 10 - start + 1)
            n = 10 - start + 1;
        if (n < 0)
            n = 0;
        if (m_mode == More)
            n += 50;
        else if (m_mode == None)
            n = 0;
        mp::odr odr;
        Z_APDU *res = odr.create_presentResponse(apdu, 0, 0);
        Z_PresentResponse *pr = res->u.presentResponse;
        Z_Records *recs = (Z_Records *) odr_malloc(odr, sizeof(*recs));
        recs->which = Z_Records_DBOSD;
        recs->u.databaseOrSurDiagnostics = (Z_NamePlusRecordList *)
            odr_malloc(odr, sizeof(Z_NamePlusRecordList));
        recs->u.databaseOrSurDiagnostics->num_records = (int) n;
        recs->u.databaseOrSurDiagnostics->records = (Z_NamePlusRecord **)
            odr_malloc(odr, sizeof(Z_NamePlusRecord *) * (n + 1));
        for (int i = 0; i < n; i++)
        {
            // The record names its position
            char xml[40];
            sprintf(xml, "<r>p%d</r>", (int) start + i);
            Z_NamePlusRecord *npr = (Z_NamePlusRecord *)
                odr_malloc(odr, sizeof(*npr));
            Z_External *ext = (Z_External *) odr_malloc(odr, sizeof(*ext));
            memset(ext, 0, sizeof(*ext));
            ext->direct_reference = odr_oiddup(odr, yaz_oid_recsyn_xml);
            ext->which = Z_External_octet;
            ext->u.octet_aligned = odr_create_Odr_oct(odr, xml, strlen(xml));
            npr->databaseName = 0;
            npr->which = Z_NamePlusRecord_databaseRecord;
            npr->u.databaseRecord = ext;
            recs->u.databaseOrSurDiagnostics->records[i] = npr;
        }
        pr->records = recs;
        *pr->numberOfRecordsReturned = n;
        package.response() = res;
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
    int presents() const { return m_presents; }
private:
    Mode m_mode;
    mutable int m_presents;
};

// Presents count records from start through present_chunk with chunks
// of 2. Returns the number of records in the response, or -1.
static int chunk_present(PresentBackend &backend, Odr_int start,
                         Odr_int count)
{
    mp::RouterChain router;
    mp::filter::PresentChunk chunk;
    const char *conf = "<filter><chunk>2</chunk></filter>";
    xmlDoc *doc = xmlParseMemory(conf, strlen(conf));
    BOOST_REQUIRE(doc);
    chunk.configure(xmlDocGetRootElement(doc), false, 0);
    xmlFreeDoc(doc);
    router.append(chunk);
    router.append(backend);

    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_presentRequest);
    *apdu->u.presentRequest->resultSetStartPoint = start;
    *apdu->u.presentRequest->numberOfRecordsRequested = count;
    mp::Package pack;
    pack.request() = apdu;
    pack.router(router).move();

    Z_GDU *gdu = pack.response().get();
    if (!gdu || gdu->which != Z_GDU_Z3950 ||
        gdu->u.z3950->which != Z_APDU_presentResponse)
        return -1;
    Z_PresentResponse *pr = gdu->u.z3950->u.presentResponse;
    if (!pr->records || pr->records->which != Z_Records_DBOSD)
        return -1;
    Z_NamePlusRecordList *l = pr->records->u.databaseOrSurDiagnostics;
    // The records must be in order, each with its own data, after the
    // list has grown.
    for (int i = 0; i < l->num_records; i++)
    {
        Z_NamePlusRecord *npr = l->records[i];
        BOOST_REQUIRE(npr &&
                      npr->which == Z_NamePlusRecord_databaseRecord &&
                      npr->u.databaseRecord->which == Z_External_octet);
        Odr_oct *oct = npr->u.databaseRecord->u.octet_aligned;
        char expect[40];
        sprintf(expect, "<r>p%d</r>", (int) start + i);
        BOOST_CHECK_EQUAL(std::string((const char *) oct->buf, oct->len),
                          expect);
    }
    BOOST_CHECK_EQUAL(*pr->numberOfRecordsReturned, l->num_records);
    return l->num_records;
}

BOOST_AUTO_TEST_CASE( test_filter_present_chunk_exact )
{
    PresentBackend backend(PresentBackend::Exact);
    BOOST_CHECK_EQUAL(chunk_present(backend, 1, 5), 5);
    BOOST_CHECK_EQUAL(backend.presents(), 3);
}

// A backend that returns more records than requested must not make
// the response hold more than requested.
BOOST_AUTO_TEST_CASE( test_filter_present_chunk_more )
{
    PresentBackend backend(PresentBackend::More);
    BOOST_CHECK_EQUAL(chunk_present(backend, 1, 5), 5);
    BOOST_CHECK_EQUAL(backend.presents(), 1);
}

// A backend that returns no records ends the chunking.
BOOST_AUTO_TEST_CASE( test_filter_present_chunk_none )
{
    PresentBackend backend(PresentBackend::None);
    BOOST_CHECK_EQUAL(chunk_present(backend, 1, 5), 0);
    BOOST_CHECK_EQUAL(backend.presents(), 1);
}

// A count far beyond the result set is not allocated up front; the
// chunking ends when the backend has no more records.
BOOST_AUTO_TEST_CASE( test_filter_present_chunk_huge_count )
{
    PresentBackend backend(PresentBackend::Exact);
    BOOST_CHECK_EQUAL(chunk_present(backend, 1, (Odr_int) 1 << 40), 10);
    BOOST_CHECK_EQUAL(backend.presents(), 6);

    PresentBackend backend2(PresentBackend::Exact);
    BOOST_CHECK_EQUAL(chunk_present(backend2, 3, (Odr_int) 1 << 61), 8);
}

// Counts that cannot be chunked go to the backend unchanged.
BOOST_AUTO_TEST_CASE( test_filter_present_chunk_bad_count )
{
    PresentBackend backend(PresentBackend::Exact);
    BOOST_CHECK_EQUAL(chunk_present(backend, 1, -1), 0);
    BOOST_CHECK_EQUAL(backend.presents(), 1);
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */
