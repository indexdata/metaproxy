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
#include <stdlib.h>
#include <string.h>

#include "filter_session_shared.hpp"
#include <metaproxy/util.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/package.hpp>

#include <boost/thread/thread.hpp>
#include <boost/thread/mutex.hpp>
#include <boost/thread/condition.hpp>

#include <yaz/diagbib1.h>
#include <libxml/parser.h>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

// One-shot flag that threads can wait for, with a timeout.
class Flag {
    boost::mutex m_mutex;
    boost::condition m_cond;
    bool m_set;
public:
    Flag() : m_set(false) {}
    void set() {
        boost::mutex::scoped_lock lock(m_mutex);
        m_set = true;
        m_cond.notify_all();
    }
    bool wait(int seconds) {
        boost::mutex::scoped_lock lock(m_mutex);
        boost::system_time end = boost::get_system_time() +
            boost::posix_time::seconds(seconds);
        while (!m_set)
            if (!m_cond.timed_wait(lock, end))
                return m_set;
        return true;
    }
};

// Backend: accepts inits, gives 10 hits for any search, and for a
// present, signals present_entered, waits for present_release and
// then gives no response, which session_shared takes as a backend
// failure.
class FilterBackend: public mp::filter::Base {
public:
    mutable Flag present_entered;
    mutable Flag present_release;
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
            Z_APDU *res = odr.create_searchResponse(apdu, 0, 0);
            *res->u.searchResponse->resultCount = 10;
            package.response() = res;
        }
        else if (apdu->which == Z_APDU_presentRequest)
        {
            present_entered.set();
            present_release.wait(10);
        }
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
};

static void send(mp::RouterChain &router, mp::Session &session,
                 Z_APDU *apdu, mp::Package &pack)
{
    pack.session() = session;
    pack.request() = apdu;
    pack.router(router).move();
}

static int init(mp::RouterChain &router, mp::Session &session)
{
    mp::odr odr;
    mp::Package pack;
    send(router, session, zget_APDU(odr, Z_APDU_initRequest), pack);
    Z_GDU *gdu = pack.response().get();
    return gdu && gdu->which == Z_GDU_Z3950 &&
        gdu->u.z3950->which == Z_APDU_initResponse &&
        *gdu->u.z3950->u.initResponse->result;
}

// Returns the hit count, or -1 if the search failed.
static Odr_int search(mp::RouterChain &router, mp::Session &session)
{
    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_searchRequest);
    mp::util::pqf(odr, apdu, "x");
    apdu->u.searchRequest->num_databaseNames = 1;
    apdu->u.searchRequest->databaseNames = (char **)
        odr_malloc(odr, sizeof(char *));
    apdu->u.searchRequest->databaseNames[0] = odr_strdup(odr, "Default");
    mp::Package pack;
    send(router, session, apdu, pack);
    Z_GDU *gdu = pack.response().get();
    if (gdu && gdu->which == Z_GDU_Z3950 &&
        gdu->u.z3950->which == Z_APDU_searchResponse &&
        !gdu->u.z3950->u.searchResponse->records)
        return *gdu->u.z3950->u.searchResponse->resultCount;
    return -1;
}

// Searches query into result set name. Returns the hit count, or
// minus the diagnostic if the search failed.
static Odr_int search_set(mp::RouterChain &router, mp::Session &session,
                          const char *query, const char *name)
{
    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_searchRequest);
    BOOST_REQUIRE(mp::util::pqf(odr, apdu, query));
    apdu->u.searchRequest->resultSetName = odr_strdup(odr, name);
    apdu->u.searchRequest->num_databaseNames = 1;
    apdu->u.searchRequest->databaseNames = (char **)
        odr_malloc(odr, sizeof(char *));
    apdu->u.searchRequest->databaseNames[0] = odr_strdup(odr, "Default");
    mp::Package pack;
    send(router, session, apdu, pack);
    Z_GDU *gdu = pack.response().get();
    BOOST_REQUIRE(gdu && gdu->which == Z_GDU_Z3950 &&
                  gdu->u.z3950->which == Z_APDU_searchResponse);
    Z_SearchResponse *res = gdu->u.z3950->u.searchResponse;
    if (!res->records)
        return *res->resultCount;
    BOOST_REQUIRE(res->records->which == Z_Records_NSD);
    return -*res->records->u.nonSurrogateDiagnostic->condition;
}

static void close_session(mp::RouterChain &router, mp::Session &session)
{
    mp::Package pack;
    pack.session() = session;
    pack.session().close();
    pack.router(router).move();
}

struct Present {
    mp::RouterChain &router;
    mp::Session &session;
    Flag &done;
    void operator() () {
        mp::odr odr;
        Z_APDU *apdu = zget_APDU(odr, Z_APDU_presentRequest);
        mp::Package pack;
        send(router, session, apdu, pack);
        done.set();
    }
};

struct Search {
    mp::RouterChain &router;
    mp::Session &session;
    Flag &done;
    Odr_int &hits;
    void operator() () {
        hits = search(router, session);
        done.set();
    }
};

// Signals search_entered when a search passes on its way to
// session_shared.
class FilterProbe: public mp::filter::Base {
public:
    mutable Flag search_entered;
    void process(mp::Package &package) const {
        Z_GDU *gdu = package.request().get();
        if (gdu && gdu->which == Z_GDU_Z3950 &&
            gdu->u.z3950->which == Z_APDU_searchRequest)
            search_entered.set();
        package.move();
    }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
};

// A search that matches a set on a busy backend waits for that
// backend. If the backend fails and is removed instead of released,
// the search must still go on, also when the backends were at
// their limit before the removal.
static void removed_while_waiting(const char *config)
{
    // The router and backend outlive ss: when ss goes, it closes its
    // cached backends through them.
    FilterBackend backend;
    FilterProbe probe;
    mp::RouterChain router;
    mp::filter::SessionShared ss;
    if (config)
    {
        xmlDocPtr doc = xmlParseMemory(config, strlen(config));
        BOOST_REQUIRE(doc);
        ss.configure(xmlDocGetRootElement(doc), true, 0);
        xmlFreeDoc(doc);
    }
    router.append(probe);
    router.append(ss);
    router.append(backend);

    mp::Session a, c;
    BOOST_REQUIRE(init(router, a));
    BOOST_REQUIRE(init(router, c));
    BOOST_REQUIRE_EQUAL(search(router, a), 10);

    // a presents; the backend holds on to it
    Flag present_done;
    Present present = { router, a, present_done };
    boost::thread t1(present);
    BOOST_REQUIRE(backend.present_entered.wait(10));

    // c searches the same; it finds a's set on the busy backend.
    // session_shared offers no signal for the wait itself, so give
    // the search, which has reached session_shared, time to get
    // there.
    Flag search_done;
    Odr_int hits = -2;
    Search s = { router, c, search_done, hits };
    boost::thread t2(s);
    BOOST_REQUIRE(probe.search_entered.wait(10));
    boost::this_thread::sleep(boost::posix_time::milliseconds(300));
    BOOST_CHECK(!search_done.wait(0));

    // the present fails, so the backend is removed
    backend.present_release.set();
    BOOST_REQUIRE(present_done.wait(10));
    t1.join();

    if (!search_done.wait(10))
    {
        // The search thread can never finish; do not destroy
        // what it uses.
        BOOST_ERROR("search still waiting for the removed backend");
        std::cout.flush();
        std::cerr.flush();
        _Exit(1);
    }
    t2.join();
    BOOST_CHECK_EQUAL(hits, 10);

    close_session(router, a);
    close_session(router, c);
}

BOOST_AUTO_TEST_CASE( test_filter_session_shared_removed_while_waiting )
{
    removed_while_waiting(0);
}

BOOST_AUTO_TEST_CASE( test_filter_session_shared_removed_at_limit )
{
    removed_while_waiting(
        "<filter type=\"session_shared\"><session max=\"1\"/></filter>");
}

// PQF for a balanced tree of n @or operators
static std::string or_tree(int n)
{
    if (n == 0)
        return "x";
    int left = (n - 1) / 2;
    return "@or " + or_tree(left) + " " + or_tree(n - 1 - left);
}

// A result set reference is replaced by the query of the set, so a
// chain of searches that each refer twice to the one before doubles
// the query each time. The expanded query must be limited.
BOOST_AUTO_TEST_CASE( test_filter_session_shared_set_growth )
{
    FilterBackend backend;
    mp::RouterChain router;
    mp::filter::SessionShared ss;
    router.append(ss);
    router.append(backend);

    mp::Session a;
    BOOST_REQUIRE(init(router, a));
    BOOST_REQUIRE_EQUAL(search_set(router, a, "x", "s0"), 10);

    // s<i> has 2^i - 1 operators: s9 has 511, s10 would have 1023
    int i;
    for (i = 1; i <= 10; i++)
    {
        char query[100], name[10];
        sprintf(query, "@and @set s%d @set s%d", i - 1, i - 1);
        sprintf(name, "s%d", i);
        Odr_int r = search_set(router, a, query, name);
        if (i < 10)
            BOOST_CHECK_EQUAL(r, 10);
        else
            BOOST_CHECK_EQUAL(r, -YAZ_BIB1_TOO_MANY_BOOLEAN_OPERATORS);
    }
    // without references: at the limit and above it
    BOOST_CHECK_EQUAL(search_set(router, a, or_tree(1000).c_str(), "big"),
                      10);
    BOOST_CHECK_EQUAL(search_set(router, a, or_tree(1001).c_str(), "big"),
                      -YAZ_BIB1_TOO_MANY_BOOLEAN_OPERATORS);
    // a reference to the largest set still works
    BOOST_CHECK_EQUAL(search_set(router, a, "@set s9", "t"), 10);

    close_session(router, a);
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */
