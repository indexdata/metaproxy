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

#include "filter_limit.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>
#include <yaz/oid_db.h>

#include <boost/thread/thread.hpp>
#include <boost/thread/mutex.hpp>
#include <boost/thread/condition.hpp>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

// Backend: records the numbers of records asked for and the element
// set of a present. A search finds hits records. With hold set, a
// search waits until released.
class FilterBackend: public mp::filter::Base {
    mutable boost::mutex m_mutex;
    mutable boost::condition m_cond;
    mutable bool m_entered, m_released;
public:
    mutable Odr_int small_bound, medium_number, present;
    mutable std::string present_esn;
    Odr_int hits;
    bool hold;
    FilterBackend() : m_entered(false), m_released(false),
                      small_bound(0), medium_number(0), present(0), hits(10),
                      hold(false) {}
    void process(mp::Package &package) const {
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_Z3950)
            return;
        mp::odr odr;
        Z_APDU *apdu = gdu->u.z3950;
        if (apdu->which == Z_APDU_searchRequest)
        {
            small_bound = *apdu->u.searchRequest->smallSetUpperBound;
            medium_number = *apdu->u.searchRequest->mediumSetPresentNumber;
            if (hold)
            {
                boost::mutex::scoped_lock lock(m_mutex);
                m_entered = true;
                m_cond.notify_all();
                while (!m_released)
                    m_cond.wait(lock);
            }
            Z_APDU *res = odr.create_searchResponse(apdu, 0, 0);
            *res->u.searchResponse->resultCount = hits;
            package.response() = res;
        }
        else if (apdu->which == Z_APDU_presentRequest)
        {
            Z_PresentRequest *pr = apdu->u.presentRequest;
            present = *pr->numberOfRecordsRequested;
            present_esn = "";
            if (pr->recordComposition &&
                pr->recordComposition->which == Z_RecordComp_simple &&
                pr->recordComposition->u.simple->which ==
                Z_ElementSetNames_generic)
                present_esn = pr->recordComposition->u.simple->u.generic;
            Z_APDU *res = odr.create_presentResponse(apdu, 0, 0);
            int n = (int) present;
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
                l->records[i] = (Z_NamePlusRecord *)
                    odr_malloc(odr, sizeof(Z_NamePlusRecord));
                l->records[i]->databaseName = 0;
                l->records[i]->which = Z_NamePlusRecord_databaseRecord;
                l->records[i]->u.databaseRecord =
                    z_ext_record_oid(odr, yaz_oid_recsyn_xml, "<r/>", 4);
            }
            res->u.presentResponse->records = recs;
            *res->u.presentResponse->numberOfRecordsReturned = n;
            *res->u.presentResponse->nextResultSetPosition = n + 1;
            package.response() = res;
        }
    }
    void wait_entered() {
        boost::mutex::scoped_lock lock(m_mutex);
        while (!m_entered)
            m_cond.wait(lock);
    }
    void release() {
        boost::mutex::scoped_lock lock(m_mutex);
        m_released = true;
        m_cond.notify_all();
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
};

static void configure(mp::filter::Limit &limit, const char *conf)
{
    xmlDocPtr doc = xmlParseMemory(conf, strlen(conf));
    BOOST_REQUIRE(doc);
    limit.configure(xmlDocGetRootElement(doc), false, 0);
    xmlFreeDoc(doc);
}

static void send(mp::RouterChain &router, mp::Session &session, Z_APDU *apdu)
{
    mp::Package pack;
    pack.session() = session;
    pack.request() = apdu;
    pack.router(router).move();
}

// Sends a search; returns the number of records in the response, and
// its present status in status.
static int search_records(mp::RouterChain &router, mp::Session &session,
                          Z_APDU *apdu, Odr_int &status)
{
    mp::Package pack;
    pack.session() = session;
    pack.request() = apdu;
    pack.router(router).move();
    Z_GDU *gdu = pack.response().get();
    BOOST_REQUIRE(gdu && gdu->which == Z_GDU_Z3950 &&
                  gdu->u.z3950->which == Z_APDU_searchResponse);
    Z_SearchResponse *res = gdu->u.z3950->u.searchResponse;
    status = res->presentStatus ? *res->presentStatus : -1;
    if (!res->records)
        return 0;
    BOOST_REQUIRE_EQUAL(res->records->which, Z_Records_DBOSD);
    BOOST_CHECK_EQUAL(*res->numberOfRecordsReturned,
                      res->records->u.databaseOrSurDiagnostics->num_records);
    return res->records->u.databaseOrSurDiagnostics->num_records;
}

static Z_ElementSetNames *esn(mp::odr &odr, const char *name)
{
    Z_ElementSetNames *e = (Z_ElementSetNames *)
        odr_malloc(odr, sizeof(*e));
    e->which = Z_ElementSetNames_generic;
    e->u.generic = odr_strdup(odr, name);
    return e;
}

static Z_APDU *search_request(mp::odr &odr, Odr_int small_bound,
                              Odr_int medium_number)
{
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_searchRequest);
    mp::util::pqf(odr, apdu, "x");
    apdu->u.searchRequest->num_databaseNames = 1;
    apdu->u.searchRequest->databaseNames = (char **)
        odr_malloc(odr, sizeof(char *));
    apdu->u.searchRequest->databaseNames[0] = odr_strdup(odr, "Default");
    *apdu->u.searchRequest->smallSetUpperBound = small_bound;
    *apdu->u.searchRequest->largeSetLowerBound = 1000;
    *apdu->u.searchRequest->mediumSetPresentNumber = medium_number;
    return apdu;
}

static void close_session(mp::RouterChain &router, mp::Session &session)
{
    mp::Package pack;
    pack.session() = session;
    pack.session().close();
    pack.router(router).move();
}

// retrieve limits records asked for in a present and in a search.
BOOST_AUTO_TEST_CASE( test_filter_limit_retrieve )
{
    mp::RouterChain router;
    mp::filter::Limit limit;
    FilterBackend backend;
    configure(limit, "<filter type=\"limit\"><limit retrieve=\"5\"/></filter>");
    router.append(limit);
    router.append(backend);
    mp::Session session;
    mp::odr odr;

    // within the limit: the search goes as it is
    send(router, session, search_request(odr, 3, 0));
    BOOST_CHECK_EQUAL(backend.small_bound, 3);
    BOOST_CHECK_EQUAL(backend.medium_number, 0);
    BOOST_CHECK_EQUAL(backend.present, 0);

    Z_APDU *apdu = zget_APDU(odr, Z_APDU_presentRequest);
    *apdu->u.presentRequest->numberOfRecordsRequested = 100;
    send(router, session, apdu);
    BOOST_CHECK_EQUAL(backend.present, 5);
    apdu = zget_APDU(odr, Z_APDU_presentRequest);
    *apdu->u.presentRequest->numberOfRecordsRequested = 2;
    send(router, session, apdu);
    BOOST_CHECK_EQUAL(backend.present, 2);

    close_session(router, session);
}

// A search that could piggyback more than retrieve records goes to the
// backend without piggyback; limit then presents at most retrieve
// records with the element set of the set size the client chose.
BOOST_AUTO_TEST_CASE( test_filter_limit_retrieve_piggyback )
{
    mp::RouterChain router;
    mp::filter::Limit limit;
    FilterBackend backend;
    configure(limit, "<filter type=\"limit\"><limit retrieve=\"5\"/></filter>");
    router.append(limit);
    router.append(backend);
    mp::Session session;
    mp::odr odr;
    Odr_int status;

    // small set: 10 hits, all of which the client asked for
    Z_APDU *apdu = search_request(odr, 100, 100);
    apdu->u.searchRequest->smallSetElementSetNames = esn(odr, "S");
    apdu->u.searchRequest->mediumSetElementSetNames = esn(odr, "M");
    BOOST_CHECK_EQUAL(search_records(router, session, apdu, status), 5);
    BOOST_CHECK_EQUAL(status, Z_PresentStatus_partial_1);
    BOOST_CHECK_EQUAL(backend.small_bound, 0);
    BOOST_CHECK_EQUAL(backend.medium_number, 0);
    BOOST_CHECK_EQUAL(backend.present, 5);
    BOOST_CHECK_EQUAL(backend.present_esn, "S");
    // the request is as the client sent it
    BOOST_CHECK_EQUAL(*apdu->u.searchRequest->smallSetUpperBound, 100);
    BOOST_CHECK_EQUAL(*apdu->u.searchRequest->mediumSetPresentNumber, 100);

    // medium set: 200 hits, 100 asked for
    backend.hits = 200;
    backend.present = 0;
    apdu = search_request(odr, 100, 100);
    apdu->u.searchRequest->smallSetElementSetNames = esn(odr, "S");
    apdu->u.searchRequest->mediumSetElementSetNames = esn(odr, "M");
    BOOST_CHECK_EQUAL(search_records(router, session, apdu, status), 5);
    BOOST_CHECK_EQUAL(status, Z_PresentStatus_partial_1);
    BOOST_CHECK_EQUAL(backend.present, 5);
    BOOST_CHECK_EQUAL(backend.present_esn, "M");

    // medium set within the limit: all asked for, status as given
    backend.hits = 200;
    apdu = search_request(odr, 100, 4);
    apdu->u.searchRequest->mediumSetElementSetNames = esn(odr, "M");
    BOOST_CHECK_EQUAL(search_records(router, session, apdu, status), 4);
    BOOST_CHECK_EQUAL(status, Z_PresentStatus_success);
    BOOST_CHECK_EQUAL(backend.present, 4);

    // large set: no records
    backend.hits = 2000;
    backend.present = 0;
    apdu = search_request(odr, 100, 100);
    BOOST_CHECK_EQUAL(search_records(router, session, apdu, status), 0);
    BOOST_CHECK_EQUAL(backend.present, 0);

    close_session(router, session);
}

struct Search {
    mp::RouterChain &router;
    mp::Session &session;
    void operator() () {
        mp::odr odr;
        send(router, session, search_request(odr, 0, 0));
    }
};

// A request still moving when its session is closed must not leave
// an entry behind; leak checking finds one that does.
BOOST_AUTO_TEST_CASE( test_filter_limit_close_while_moving )
{
    mp::RouterChain router;
    mp::filter::Limit limit;
    FilterBackend backend;
    backend.hold = true;
    configure(limit, "<filter type=\"limit\"><limit pdu=\"1000\"/></filter>");
    router.append(limit);
    router.append(backend);
    mp::Session session;

    Search s = { router, session };
    boost::thread t(s);
    backend.wait_entered();
    close_session(router, session);
    backend.release();
    t.join();
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */
