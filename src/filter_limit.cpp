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
#include "filter_limit.hpp"

#include <time.h>
#include <yaz/log.h>
#include <yazpp/timestat.h>
#include <boost/shared_ptr.hpp>
#include <metaproxy/package.hpp>
#include <metaproxy/util.hpp>
#ifdef _WIN32
#include <windows.h>
#endif

namespace mp = metaproxy_1;
namespace yf = mp::filter;

namespace metaproxy_1 {
    namespace filter {
        class Limit::Ses {
        public:
            yazpp_1::TimeStat bw_stat;
            yazpp_1::TimeStat pdu_stat;
            yazpp_1::TimeStat search_stat;
            Ses() : bw_stat(60), pdu_stat(60), search_stat(60) {};
        };

        class Limit::Impl {
        public:
            Impl();
            ~Impl();
            void process(metaproxy_1::Package & package);
            void configure(const xmlNode * ptr);
        private:
            typedef boost::shared_ptr<Limit::Ses> SesPtr;
            boost::mutex m_session_mutex;
            std::map<mp::Session,SesPtr> m_sessions;
            int m_bw_max;
            int m_pdu_max;
            int m_search_max;
            int m_max_record_retrieve;
        };
    }
}

// define Pimpl wrapper forwarding to Impl

yf::Limit::Limit() : m_p(new Impl)
{
}

yf::Limit::~Limit()
{  // must have a destructor because of boost::scoped_ptr
}

void yf::Limit::configure(const xmlNode *xmlnode, bool test_only,
                          const char *path)
{
    m_p->configure(xmlnode);
}

void yf::Limit::process(mp::Package &package) const
{
    m_p->process(package);
}


// define Implementation stuff

yf::Limit::Impl::Impl() : m_bw_max(0), m_pdu_max(0), m_search_max(0),
                          m_max_record_retrieve(0)
{
}

yf::Limit::Impl::~Impl()
{
}

void yf::Limit::Impl::configure(const xmlNode *ptr)
{
    for (ptr = ptr->children; ptr; ptr = ptr->next)
    {
        if (ptr->type != XML_ELEMENT_NODE)
            continue;
        if (!strcmp((const char *) ptr->name, "limit"))
        {
            const struct _xmlAttr *attr;
            for (attr = ptr->properties; attr; attr = attr->next)
            {
                if (!strcmp((const char *) attr->name, "bandwidth"))
                    m_bw_max = mp::xml::get_int(attr->children, 0);
                else if (!strcmp((const char *) attr->name, "pdu"))
                    m_pdu_max = mp::xml::get_int(attr->children, 0);
                else if (!strcmp((const char *) attr->name, "search"))
                    m_search_max = mp::xml::get_int(attr->children, 0);
                else if (!strcmp((const char *) attr->name, "retrieve"))
                    m_max_record_retrieve =
                        mp::xml::get_int(attr->children, 0);
                else
                    throw mp::filter::FilterException(
                        "Bad attribute " + std::string((const char *)
                                                       attr->name));
            }
        }
        else
        {
            throw mp::filter::FilterException("Bad element "
                                               + std::string((const char *)
                                                             ptr->name));
        }
    }
}

// Caps a requested number of records.
static void limit_records(Odr_int *n, int max)
{
    if (n && *n > max)
        *n = max;
}

// The piggyback settings of a search request.
struct Piggyback {
    Odr_int small_bound, large_bound, medium_number;
    void get(const Z_SearchRequest *sr) {
        small_bound = *sr->smallSetUpperBound;
        large_bound = *sr->largeSetLowerBound;
        medium_number = *sr->mediumSetPresentNumber;
    }
    void set(Z_SearchRequest *sr) const {
        *sr->smallSetUpperBound = small_bound;
        *sr->largeSetLowerBound = large_bound;
        *sr->mediumSetPresentNumber = medium_number;
    }
};

// Gets the records that the search request sr would have had
// piggybacked, at most max of them, with a present. The search
// went to the backend with piggyback disabled, so that a small or
// medium set keeps the element set chosen for it. pp has the route
// of package from this filter.
static void present_piggyback(mp::Package &package, mp::Package &pp,
                              Z_SearchRequest *sr, int max)
{
    Z_GDU *gdu = package.response().get();
    if (!gdu || gdu->which != Z_GDU_Z3950 ||
        gdu->u.z3950->which != Z_APDU_searchResponse)
        return;
    Z_SearchResponse *res = gdu->u.z3950->u.searchResponse;
    if (res->records || !*res->searchStatus || package.session().is_closed())
        return;
    Odr_int hits = *res->resultCount;
    Odr_int number = 0;
    mp::util::piggyback_sr(sr, hits, number, 0);
    if (number <= 0)
        return;
    bool partial = number > max;
    if (partial)
        number = max;

    mp::odr odr;
    Z_APDU *apdu = zget_APDU(odr, Z_APDU_presentRequest);
    Z_PresentRequest *pr = apdu->u.presentRequest;
    pr->resultSetId = sr->resultSetName;
    *pr->resultSetStartPoint = 1;
    *pr->numberOfRecordsRequested = number;
    pr->preferredRecordSyntax = sr->preferredRecordSyntax;
    pr->recordComposition =
        mp::util::piggyback_to_RecordComposition(odr, hits, sr);
    pp.request() = apdu;
    pp.move();

    if (pp.session().is_closed())
        package.session().close();
    Z_GDU *p_gdu = pp.response().get();
    if (!p_gdu || p_gdu->which != Z_GDU_Z3950 ||
        p_gdu->u.z3950->which != Z_APDU_presentResponse)
    {
        package.response() = pp.response();
        return;
    }
    Z_PresentResponse *p_res = p_gdu->u.z3950->u.presentResponse;
    res->records = p_res->records;
    *res->numberOfRecordsReturned = *p_res->numberOfRecordsReturned;
    *res->nextResultSetPosition = *p_res->nextResultSetPosition;
    res->presentStatus = p_res->presentStatus;
    if (partial && res->presentStatus &&
        *res->presentStatus == Z_PresentStatus_success)
        *res->presentStatus = Z_PresentStatus_partial_1;
    // copy the search response, so that it owns the records
    package.response() = yazpp_1::GDU(gdu);
}

void yf::Limit::Impl::process(mp::Package &package)
{
    int sz = 0;
    // a search of which this filter fetches the piggyback records
    Z_SearchRequest *piggyback_sr = 0;
    Piggyback piggyback;
    {
        boost::mutex::scoped_lock scoped_lock(m_session_mutex);

        // A closed session gets no entry: it would never be removed.
        if (!package.session().is_closed() &&
            m_sessions.find(package.session()) == m_sessions.end())
            m_sessions[package.session()] = SesPtr(new yf::Limit::Ses);

        Z_GDU *gdu = package.request().get();
        if (gdu && gdu->which == Z_GDU_Z3950)
        {
            sz += package.request().get_size();
            // we're getting a Z39.50 package
            Z_APDU *apdu = gdu->u.z3950;
            std::map<mp::Session,SesPtr>::iterator it =
                m_sessions.find(package.session());
            if (apdu->which == Z_APDU_searchRequest &&
                it != m_sessions.end())
                it->second->search_stat.add_bytes(1);
            if (m_max_record_retrieve)
            {
                if (apdu->which == Z_APDU_presentRequest)
                {
                    Z_PresentRequest *pr = apdu->u.presentRequest;
                    limit_records(pr->numberOfRecordsRequested,
                                  m_max_record_retrieve);
                }
                else if (apdu->which == Z_APDU_searchRequest)
                {
                    // Records returned with the search response. A
                    // small set has all its records returned, so its
                    // bound decides more than how many. If the
                    // records may be too many, piggyback is disabled
                    // and this filter presents them.
                    Z_SearchRequest *sr = apdu->u.searchRequest;
                    piggyback.get(sr);
                    if (piggyback.small_bound - 1 > m_max_record_retrieve ||
                        (piggyback.medium_number > m_max_record_retrieve &&
                         piggyback.large_bound >= piggyback.small_bound))
                    {
                        piggyback_sr = sr;
                        *sr->smallSetUpperBound = 0;
                        *sr->largeSetLowerBound = 1;
                        *sr->mediumSetPresentNumber = 0;
                    }
                }
            }
        }
    }
    // the route on from here, for the present of piggyback_sr
    mp::Package pp(package.session(), package.origin());
    if (piggyback_sr)
        pp.copy_filter(package);
    package.move();
    if (piggyback_sr)
    {
        piggyback.set(piggyback_sr);
        present_piggyback(package, pp, piggyback_sr, m_max_record_retrieve);
    }
    int reduce = 0;
    {
        boost::mutex::scoped_lock scoped_lock(m_session_mutex);

        // The entry may be gone: a close of the session processed
        // while this package was moving.
        std::map<mp::Session,SesPtr>::iterator it =
            m_sessions.find(package.session());
        if (it != m_sessions.end() && package.session().is_closed())
            m_sessions.erase(it);
        else if (it != m_sessions.end())
        {
            SesPtr ses = it->second;
            sz += package.response().get_size();

            ses->bw_stat.add_bytes(sz);
            ses->pdu_stat.add_bytes(1);

            int bw_total = ses->bw_stat.get_total();
            int pdu_total = ses->pdu_stat.get_total();
            int search_total = ses->search_stat.get_total();

            if (m_search_max)
                reduce += search_total / m_search_max;
            if (m_bw_max)
                reduce += (bw_total/m_bw_max);
            if (m_pdu_max)
            {
                if (pdu_total > m_pdu_max)
                {
                    int nreduce = (m_pdu_max >= 60) ? 1 : 60/m_pdu_max;
                    reduce = (reduce > nreduce) ? reduce : nreduce;
                }
            }
        }
    }
    if (reduce)
    {
        std::ostringstream os;
        os << "S" << " "
           << package
           << " sleeping "
           << reduce
           << " seconds";
        yaz_log(YLOG_LOG, "%s", os.str().c_str());
#ifdef _WIN32
        Sleep(reduce * 1000);
#else
        sleep(reduce);
#endif
    }
}


static mp::filter::Base* filter_creator()
{
    return new mp::filter::Limit;
}

extern "C" {
    struct metaproxy_1_filter_struct metaproxy_1_filter_limit = {
        0,
        "limit",
        filter_creator
    };
}


/*
 * Local variables:
 * c-basic-offset: 4
 * c-file-style: "Stroustrup"
 * indent-tabs-mode: nil
 * End:
 * vim: shiftwidth=4 tabstop=8 expandtab
 */

