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

#include <boost/thread/thread.hpp>
#include <boost/thread/mutex.hpp>
#include <boost/thread/condition.hpp>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

// Backend: records the numbers of records asked for. With hold set,
// a search waits until released.
class FilterBackend: public mp::filter::Base {
    mutable boost::mutex m_mutex;
    mutable boost::condition m_cond;
    mutable bool m_entered, m_released;
public:
    mutable Odr_int small, medium, present;
    bool hold;
    FilterBackend() : m_entered(false), m_released(false),
                      small(0), medium(0), present(0), hold(false) {}
    void process(mp::Package &package) const {
        Z_GDU *gdu = package.request().get();
        if (!gdu || gdu->which != Z_GDU_Z3950)
            return;
        mp::odr odr;
        Z_APDU *apdu = gdu->u.z3950;
        if (apdu->which == Z_APDU_searchRequest)
        {
            small = *apdu->u.searchRequest->smallSetUpperBound;
            medium = *apdu->u.searchRequest->mediumSetPresentNumber;
            if (hold)
            {
                boost::mutex::scoped_lock lock(m_mutex);
                m_entered = true;
                m_cond.notify_all();
                while (!m_released)
                    m_cond.wait(lock);
            }
            package.response() = odr.create_searchResponse(apdu, 0, 0);
        }
        else if (apdu->which == Z_APDU_presentRequest)
        {
            present = *apdu->u.presentRequest->numberOfRecordsRequested;
            package.response() = odr.create_presentResponse(apdu, 0, 0);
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

static Z_APDU *search_request(mp::odr &odr, Odr_int small, Odr_int medium)
{
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_searchRequest);
    mp::util::pqf(odr, apdu, "x");
    apdu->u.searchRequest->num_databaseNames = 1;
    apdu->u.searchRequest->databaseNames = (char **)
        odr_malloc(odr, sizeof(char *));
    apdu->u.searchRequest->databaseNames[0] = odr_strdup(odr, "Default");
    *apdu->u.searchRequest->smallSetUpperBound = small;
    *apdu->u.searchRequest->largeSetLowerBound = 1000;
    *apdu->u.searchRequest->mediumSetPresentNumber = medium;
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

    send(router, session, search_request(odr, 100, 100));
    BOOST_CHECK_EQUAL(backend.small, 5);
    BOOST_CHECK_EQUAL(backend.medium, 5);
    send(router, session, search_request(odr, 3, 0));
    BOOST_CHECK_EQUAL(backend.small, 3);
    BOOST_CHECK_EQUAL(backend.medium, 0);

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
