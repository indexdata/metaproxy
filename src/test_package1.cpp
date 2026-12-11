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

#include <metaproxy/package.hpp>
#include <metaproxy/router_chain.hpp>
#include <metaproxy/filter.hpp>

#define BOOST_TEST_MAIN
#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>

using namespace boost::unit_test;
namespace mp = metaproxy_1;

BOOST_AUTO_TEST_CASE( test_package1_1 )
{
    try {
        mp::Package package1;

        mp::Origin origin;
        mp::Session session;
        mp::Package package2(package1.session(), origin);

        BOOST_CHECK_EQUAL(package1.session().id(), package2.session().id());
    }
    catch ( ... ) {
        BOOST_CHECK (false);
    }
}

// Counts the packages that reach it.
class FilterCount: public mp::filter::Base {
public:
    mutable int count;
    FilterCount() : count(0) {}
    void process(mp::Package &package) const { count++; }
    void configure(const xmlNode *ptr, bool test_only, const char *path) {}
};

// A package may be routed again: router() replaces the route position
// it had, which used to leak.
BOOST_AUTO_TEST_CASE( test_package1_router_again )
{
    mp::RouterChain router;
    FilterCount f;
    router.append(f);

    mp::Package package;
    for (int i = 0; i < 3; i++)
        package.router(router).move();
    BOOST_CHECK_EQUAL(f.count, 3);
}

// copy_route of a package without a route gives a package without one.
BOOST_AUTO_TEST_CASE( test_package1_copy_no_route )
{
    mp::RouterChain router;
    FilterCount f;
    router.append(f);

    mp::Package routed;
    routed.router(router);
    mp::Package unrouted;
    routed.copy_route(unrouted);
    routed.move();
    BOOST_CHECK_EQUAL(f.count, 0);

    unrouted.copy_filter(routed);
    unrouted.move();
    BOOST_CHECK_EQUAL(f.count, 0);
}

/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */

