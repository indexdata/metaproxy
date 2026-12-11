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

#include "filter_virt_db.hpp"
#include <metaproxy/package.hpp>

#include <boost/thread/mutex.hpp>
#include <boost/thread/condition.hpp>
#include <boost/shared_ptr.hpp>

#include <metaproxy/util.hpp>

#include <yaz/zgdu.h>
#include <yaz/otherinfo.h>
#include <yaz/diagbib1.h>
#include <yaz/match_glob.h>
#include <yaz/log.h>
#include <yaz/oid_db.h>

#include <map>
#include <iostream>

namespace mp = metaproxy_1;
namespace yf = mp::filter;

namespace metaproxy_1 {
    namespace filter {

        struct VirtualDB::Set {
            Set(BackendPtr b, std::string setname);
            Set();
            ~Set();

            BackendPtr m_backend;
            std::string m_setname;
        };
        struct VirtualDB::Map {
            Map(std::string database, std::list<std::string> targets, std::string route);
            Map(std::string database, std::string target, std::string route);
            Map();
            bool match(const std::string db) const;
            std::string m_dbpattern;
            std::list<std::string> m_targets;
            std::string m_route;
        };
        struct VirtualDB::Backend {
            mp::Session m_backend_session;
            std::list<std::string> m_frontend_databases;
            std::list<std::string> m_targets;
            std::string m_route;
            bool m_named_result_sets;
        };
        struct VirtualDB::Frontend {
            Frontend(Rep *rep);
            ~Frontend();
            mp::Session m_session;
            bool m_is_virtual;
            bool m_in_use;
            yazpp_1::GDU m_init_gdu;
            std::list<BackendPtr> m_backend_list;
            std::map<std::string,VirtualDB::Set> m_sets;

            void search(Package &package, Z_APDU *apdu);
            void present(Package &package, Z_APDU *apdu);
            void scan(Package &package, Z_APDU *apdu);
            int relay_apdu(Package &package, Z_APDU *apdu);

            void close(Package &package);
            typedef std::map<std::string,VirtualDB::Set>::iterator Sets_it;

            void fixup_package(Package &p, BackendPtr b);
            void fixup_npr_record(ODR odr, Z_NamePlusRecord *npr,
                                  BackendPtr b);
            void fixup_npr_records(ODR odr, Z_Records *records,
                                   BackendPtr b);

            BackendPtr create_backend_from_databases(
                std::list<std::string> databases,
                int &error_code,
                std::string &failing_database);

            BackendPtr init_backend(std::list<std::string> database,
                                    Package &package,
                                    int &error_code, std::string &addinfo);
            BackendPtr init_created_backend(BackendPtr b,
                                            std::list<std::string> databases,
                                            Package &package,
                                            int &error_code,
                                            std::string &addinfo);
            BackendPtr new_backend(std::list<std::string> databases,
                                   Package &package,
                                   int &error_code, std::string &addinfo);
            void use_backend(BackendPtr b);
            void drop_sets(BackendPtr b);
            void close_backend(Package &package, BackendPtr b);
            Rep *m_p;
        };
        class VirtualDB::Rep {
            friend class VirtualDB;
            friend struct Frontend;

            FrontendPtr get_frontend(Package &package);
            void release_frontend(Package &package);
            void refresh_torus();
        private:
            std::list<VirtualDB::Map>m_maps;
            typedef std::map<std::string,VirtualDB::Set>::iterator Sets_it;
            boost::mutex m_mutex;
            boost::condition m_cond_session_ready;
            std::map<mp::Session, FrontendPtr> m_clients;
            bool pass_vhosts;
            size_t m_max_backends;
        };
    }
}

yf::VirtualDB::BackendPtr yf::VirtualDB::Frontend::create_backend_from_databases(
    std::list<std::string> databases, int &error_code, std::string &addinfo)
{
    BackendPtr b(new Backend);
    std::list<std::string>::const_iterator db_it = databases.begin();

    b->m_frontend_databases = databases;
    b->m_named_result_sets = false;

    bool first_route = true;

    std::map<std::string,bool> targets_dedup;
    for (; db_it != databases.end(); db_it++)
    {
        std::list<VirtualDB::Map>::const_iterator map_it;
        map_it = m_p->m_maps.begin();
        while (map_it != m_p->m_maps.end())
        {
            if (map_it->match(*db_it))
                break;
            map_it++;
        }

        if (map_it == m_p->m_maps.end())  // database not found
        {
            error_code = YAZ_BIB1_DATABASE_DOES_NOT_EXIST;
            addinfo = *db_it;
            BackendPtr ptr;
            return ptr;
        }
        std::list<std::string>::const_iterator t_it =
            map_it->m_targets.begin();
        for (; t_it != map_it->m_targets.end(); t_it++) {
            if (!targets_dedup[*t_it])
            {
                targets_dedup[*t_it] = true;
                b->m_targets.push_back(*t_it);
            }
        }

        // see if we have a route conflict.
        if (!first_route && b->m_route != map_it->m_route)
        {
            // we have a conflict.. routing must be same for all
            error_code =  YAZ_BIB1_COMBI_OF_SPECIFIED_DATABASES_UNSUPP;
            BackendPtr ptr;
            return ptr;
        }
        b->m_route = map_it->m_route;
        first_route = false;
    }
    return b;
}

yf::VirtualDB::BackendPtr yf::VirtualDB::Frontend::init_backend(
    std::list<std::string> databases, mp::Package &package,
    int &error_code, std::string &addinfo)
{
    BackendPtr b = create_backend_from_databases(databases, error_code,
                                                 addinfo);
    if (!b)
        return b;
    return init_created_backend(b, databases, package, error_code, addinfo);
}

// Inits the backend session of b, made by create_backend_from_databases.
yf::VirtualDB::BackendPtr yf::VirtualDB::Frontend::init_created_backend(
    BackendPtr b, std::list<std::string> databases, mp::Package &package,
    int &error_code, std::string &addinfo)
{
    Package init_package(b->m_backend_session, package.origin());
    init_package.copy_filter(package);

    mp::odr odr;

    Z_APDU *init_apdu = zget_APDU(odr, Z_APDU_initRequest);

    mp::util::set_vhost_otherinfo(&init_apdu->u.initRequest->otherInfo, odr,
                                   b->m_targets);
    Z_InitRequest *req = init_apdu->u.initRequest;

    // copy stuff from Frontend Init Request
    Z_GDU *org_gdu = m_init_gdu.get();
    Z_InitRequest *org_init = org_gdu->u.z3950->u.initRequest;


    const char *peer_name = yaz_oi_get_string_oid(
        &org_init->otherInfo, yaz_oid_userinfo_client_ip, 1, 0);
    if (peer_name)
        yaz_oi_set_string_oid(&init_apdu->u.initRequest->otherInfo, odr,
                              yaz_oid_userinfo_client_ip, 1, peer_name);

    req->idAuthentication = org_init->idAuthentication;
    req->implementationId = org_init->implementationId;
    req->implementationName = org_init->implementationName;
    req->implementationVersion = org_init->implementationVersion;
    *req->preferredMessageSize = *org_init->preferredMessageSize;
    *req->maximumRecordSize = *org_init->maximumRecordSize;

    ODR_MASK_SET(req->options, Z_Options_search);
    ODR_MASK_SET(req->options, Z_Options_present);
    ODR_MASK_SET(req->options, Z_Options_namedResultSets);
    ODR_MASK_SET(req->options, Z_Options_scan);

    ODR_MASK_SET(req->protocolVersion, Z_ProtocolVersion_1);
    ODR_MASK_SET(req->protocolVersion, Z_ProtocolVersion_2);
    ODR_MASK_SET(req->protocolVersion, Z_ProtocolVersion_3);

    init_package.request() = init_apdu;

    init_package.move(b->m_route);  // sending init

    Z_GDU *gdu = init_package.response().get();
    // we hope to get an init response
    error_code = 0;
    if (gdu && gdu->which == Z_GDU_Z3950
        && gdu->u.z3950->which == Z_APDU_initResponse)
    {
        Z_InitResponse *res = gdu->u.z3950->u.initResponse;
        if (ODR_MASK_GET(res->options, Z_Options_namedResultSets))
        {
            b->m_named_result_sets = true;
        }
        if (*res->result && !init_package.session().is_closed())
        {
            m_backend_list.push_back(b);
            return b;
        }
        mp::util::get_init_diagnostics(res, error_code, addinfo);
    }
    if (error_code == 0)
    {
        std::list<std::string>::const_iterator db_it = databases.begin();
        error_code = YAZ_BIB1_ACCESS_TO_SPECIFIED_DATABASE_DENIED;
        if (db_it != databases.end())
            addinfo = *db_it;
    }
    if (!init_package.session().is_closed())
    {
        Package close_package(b->m_backend_session, package.origin());
        close_package.copy_filter(package);
        close_package.session().close();
        close_package.move(b->m_route);  // closing it
    }
    BackendPtr null;
    return null;
}

// m_backend_list is kept with the least recently used backend first.
void yf::VirtualDB::Frontend::use_backend(BackendPtr b)
{
    m_backend_list.remove(b);
    m_backend_list.push_back(b);
}

// Forgets the result sets that b holds.
void yf::VirtualDB::Frontend::drop_sets(BackendPtr b)
{
    Sets_it it = m_sets.begin();
    while (it != m_sets.end())
    {
        if (it->second.m_backend == b)
            m_sets.erase(it++);
        else
            it++;
    }
}

void yf::VirtualDB::Frontend::close_backend(mp::Package &package,
                                            BackendPtr b)
{
    drop_sets(b);
    m_backend_list.remove(b);
    b->m_backend_session.close();
    Package close_package(b->m_backend_session, package.origin());
    close_package.copy_filter(package);
    close_package.move(b->m_route);
}

// Returns a backend for databases that is not in use for a result
// set the client may still want, but one for which a new backend
// would otherwise be created. With max-backends reached, that is the
// least recently used backend for the same databases. Failing that,
// the least recently used backend is closed and a new one made, so a
// client cannot make an unbounded number of backend sessions. A
// request for databases that cannot be served closes nothing.
yf::VirtualDB::BackendPtr yf::VirtualDB::Frontend::new_backend(
    std::list<std::string> databases, mp::Package &package,
    int &error_code, std::string &addinfo)
{
    BackendPtr b = create_backend_from_databases(databases, error_code,
                                                 addinfo);
    if (!b)
        return b;
    if (m_backend_list.size() >= m_p->m_max_backends)
    {
        std::list<BackendPtr>::const_iterator it = m_backend_list.begin();
        for (; it != m_backend_list.end(); it++)
            if (mp::util::match((*it)->m_frontend_databases, databases))
                return *it;
        close_backend(package, m_backend_list.front());
    }
    return init_created_backend(b, databases, package, error_code, addinfo);
}

void yf::VirtualDB::Frontend::search(mp::Package &package, Z_APDU *apdu_req)
{
    yazpp_1::GDU ngdu(apdu_req);
    Z_SearchRequest *req = ngdu.get()->u.z3950->u.searchRequest;
    std::string vhost;
    std::string resultSetId = req->resultSetName;
    mp::odr odr;

    std::list<std::string> databases;
    int i;
    for (i = 0; i<req->num_databaseNames; i++)
        databases.push_back(req->databaseNames[i]);

    Sets_it sets_it = m_sets.find(req->resultSetName);
    bool override_set = false;
    if (sets_it != m_sets.end())
    {
        // result set already exist
        // if replace indicator is off: we return diagnostic if
        // result set already exist.
        if (*req->replaceIndicator == 0)
        {
            Z_APDU *apdu =
                odr.create_searchResponse(
                    apdu_req,
                    YAZ_BIB1_RESULT_SET_EXISTS_AND_REPLACE_INDICATOR_OFF,
                    0);
            package.response() = apdu;

            return;
        }
        override_set = true;
    }
    BackendPtr b; // null for now
    // a set being replaced: use its backend if it has the databases
    if (override_set &&
        mp::util::match(sets_it->second.m_backend->m_frontend_databases,
                        databases))
        b = sets_it->second.m_backend;
    // pick up any existing database with named result sets
    std::list<BackendPtr>::const_iterator map_it;
    map_it = m_backend_list.begin();
    for (; !b && map_it != m_backend_list.end(); map_it++)
    {
        BackendPtr tmp = *map_it;
        if (mp::util::match(tmp->m_frontend_databases, databases) &&
            tmp->m_named_result_sets)
        {
            b = *map_it;
        }
    }
    if (!b)  // no backend yet. Must create a new one
    {
        int error_code;
        std::string addinfo;
        b = new_backend(databases, package, error_code, addinfo);
        if (!b)
        {
            // did not get a backend (unavailable somehow?)

            Z_APDU *apdu =
                odr.create_searchResponse(
                    apdu_req, error_code, addinfo.c_str());
            package.response() = apdu;
            return;
        }
    }
    use_backend(b);
    m_sets.erase(req->resultSetName);
    // Without named result sets the backend has one result set, which
    // this search replaces: other sets that refer to it are gone.
    if (!b->m_named_result_sets)
        drop_sets(b);
    // sending search to backend
    Package search_package(b->m_backend_session, package.origin());

    search_package.copy_filter(package);

    std::string backend_setname;
    if (b->m_named_result_sets)
    {
        backend_setname = std::string(req->resultSetName);
    }
    else
    {
        backend_setname = "default";
        req->resultSetName = odr_strdup(odr, backend_setname.c_str());
    }

    // pick first targets spec and move the databases from it ..
    std::list<std::string>::const_iterator t_it = b->m_targets.begin();
    if (t_it != b->m_targets.end())
    {
        mp::util::set_databases_from_zurl(odr, *t_it,
                                                &req->num_databaseNames,
                                                &req->databaseNames);
    }

    *req->replaceIndicator = 1;

    search_package.request() = ngdu;

    search_package.move(b->m_route);

    if (search_package.session().is_closed())
    {
        package.response() = search_package.response();
        package.session().close();
        return;
    }

    Z_GDU *gdu = search_package.response().get();
    if (gdu && gdu->which == Z_GDU_Z3950
        && gdu->u.z3950->which == Z_APDU_searchResponse)
    {
        Z_SearchResponse *b_resp = gdu->u.z3950->u.searchResponse;
        Z_Records *z_records = b_resp->records;
        if (!z_records || (z_records && z_records->which == Z_Records_DBOSD))
        {
            m_sets[resultSetId] = VirtualDB::Set(b, backend_setname);
            fixup_package(search_package, b);
        }
    }
    package.response() = search_package.response();
}

yf::VirtualDB::Frontend::Frontend(Rep *rep)
{
    m_p = rep;
    m_is_virtual = false;
}

void yf::VirtualDB::Frontend::close(mp::Package &package)
{
    std::list<BackendPtr>::const_iterator b_it;

    for (b_it = m_backend_list.begin(); b_it != m_backend_list.end(); b_it++)
    {
        (*b_it)->m_backend_session.close();
        Package close_package((*b_it)->m_backend_session, package.origin());
        close_package.copy_filter(package);
        close_package.move((*b_it)->m_route);
    }
    m_backend_list.clear();
}

yf::VirtualDB::Frontend::~Frontend()
{
}

yf::VirtualDB::FrontendPtr yf::VirtualDB::Rep::get_frontend(mp::Package &package)
{
    boost::mutex::scoped_lock lock(m_mutex);

    std::map<mp::Session,yf::VirtualDB::FrontendPtr>::iterator it;

    while(true)
    {
        it = m_clients.find(package.session());
        if (it == m_clients.end())
            break;

        if (!it->second->m_in_use)
        {
            it->second->m_in_use = true;
            return it->second;
        }
        m_cond_session_ready.wait(lock);
    }
    FrontendPtr f(new Frontend(this));
    m_clients[package.session()] = f;
    f->m_in_use = true;
    return f;
}

void yf::VirtualDB::Rep::release_frontend(mp::Package &package)
{
    boost::mutex::scoped_lock lock(m_mutex);
    std::map<mp::Session,yf::VirtualDB::FrontendPtr>::iterator it;

    it = m_clients.find(package.session());
    if (it != m_clients.end())
    {
        if (package.session().is_closed())
        {
            it->second->close(package);
            m_clients.erase(it);
        }
        else
        {
            it->second->m_in_use = false;
        }
        m_cond_session_ready.notify_all();
    }
}


yf::VirtualDB::Set::Set(BackendPtr b, std::string setname)
    :  m_backend(b), m_setname(setname)
{
}


yf::VirtualDB::Set::Set()
{
}


yf::VirtualDB::Set::~Set()
{
}

yf::VirtualDB::Map::Map(std::string database,
                        std::list<std::string> targets, std::string route)
    : m_dbpattern(database), m_targets(targets), m_route(route)
{
}

yf::VirtualDB::Map::Map(std::string database,
                        std::string target, std::string route)
    : m_dbpattern(database), m_route(route)
{
    m_targets.push_back(target);
}


yf::VirtualDB::Map::Map()
{
}

bool yf::VirtualDB::Map::match(const std::string db) const
{
    std::string norm_db = mp::util::database_name_normalize(db);
    if (yaz_match_glob(m_dbpattern.c_str(), norm_db.c_str()))
        return true;
    return false;
}

yf::VirtualDB::VirtualDB() : m_p(new VirtualDB::Rep)
{
    m_p->pass_vhosts = false;
    m_p->m_max_backends = 10;
}

yf::VirtualDB::~VirtualDB() {
}

void yf::VirtualDB::Frontend::fixup_npr_record(ODR odr, Z_NamePlusRecord *npr,
                                             BackendPtr b)
{
    if (npr->databaseName)
    {
        std::string b_database = std::string(npr->databaseName);

        // consider each of the frontend databases..
        std::list<std::string>::const_iterator db_it;
        for (db_it = b->m_frontend_databases.begin();
             db_it != b->m_frontend_databases.end(); db_it++)
        {
            // see which target it corresponds to.. (if any)
            std::list<VirtualDB::Map>::const_iterator map_it =
                m_p->m_maps.begin();
            while (map_it != m_p->m_maps.end())
            {
                if (map_it->match(*db_it))
                    break;
                map_it++;
            }
            if (map_it != m_p->m_maps.end())
            {
                std::list<std::string>::const_iterator t
                    = map_it->m_targets.begin();
                while (t != map_it->m_targets.end())
                {
                    if (*t == b_database)
                    {
                        npr->databaseName = odr_strdup(odr, (*db_it).c_str());
                        return;
                    }
                    t++;
                }
            }

        }
        db_it = b->m_frontend_databases.begin();
        if (db_it != b->m_frontend_databases.end())
        {
            std::string database = *db_it;
            npr->databaseName = odr_strdup(odr, database.c_str());
        }
    }
}

void yf::VirtualDB::Frontend::fixup_npr_records(ODR odr, Z_Records *records,
                                              BackendPtr b)
{
    if (records && records->which == Z_Records_DBOSD)
    {
        Z_NamePlusRecordList *nprlist = records->u.databaseOrSurDiagnostics;
        int i;
        for (i = 0; i < nprlist->num_records; i++)
        {
            fixup_npr_record(odr, nprlist->records[i], b);
        }
    }
}

void yf::VirtualDB::Frontend::fixup_package(mp::Package &p, BackendPtr b)
{
    Z_GDU *gdu = p.response().get();
    mp::odr odr;

    if (gdu && gdu->which == Z_GDU_Z3950)
    {
        Z_APDU *apdu = gdu->u.z3950;
        if (apdu->which == Z_APDU_presentResponse)
        {
            fixup_npr_records(odr, apdu->u.presentResponse->records, b);
            p.response() = gdu;
        }
        else if (apdu->which == Z_APDU_searchResponse)
        {
            fixup_npr_records(odr,  apdu->u.searchResponse->records, b);
            p.response() = gdu;
        }
    }
}

void yf::VirtualDB::Frontend::present(mp::Package &package, Z_APDU *apdu_req)
{
    yazpp_1::GDU ngdu(apdu_req);
    Z_PresentRequest *req = ngdu.get()->u.z3950->u.presentRequest;
    std::string resultSetId = req->resultSetId;
    mp::odr odr;

    Sets_it sets_it = m_sets.find(resultSetId);
    if (sets_it == m_sets.end())
    {
        Z_APDU *apdu =
            odr.create_presentResponse(
                apdu_req,
                YAZ_BIB1_SPECIFIED_RESULT_SET_DOES_NOT_EXIST,
                resultSetId.c_str());
        package.response() = apdu;
        return;
    }
    use_backend(sets_it->second.m_backend);
    Session *id =
        new mp::Session(sets_it->second.m_backend->m_backend_session);

    // sending present to backend
    Package present_package(*id, package.origin());
    present_package.copy_filter(package);

    req->resultSetId = odr_strdup(odr, sets_it->second.m_setname.c_str());

    present_package.request() = ngdu;

    present_package.move(sets_it->second.m_backend->m_route);

    fixup_package(present_package, sets_it->second.m_backend);

    if (present_package.session().is_closed())
    {
        package.response() = present_package.response();
        package.session().close();
    }
    else
    {
        package.response() = present_package.response();
    }
    delete id;
}

int yf::VirtualDB::Frontend::relay_apdu(mp::Package &package, Z_APDU *apdu_req)
{
    int no = 0;
    std::list<BackendPtr>::const_iterator map_it;
    map_it = m_backend_list.begin();
    for (; map_it != m_backend_list.end(); map_it++)
    {
        BackendPtr b = *map_it;

        Package relay_package(b->m_backend_session, package.origin());
        relay_package.copy_filter(package);

        relay_package.request() = yazpp_1::GDU(apdu_req);

        relay_package.move(b->m_route);
        package.response() = relay_package.response();
        no++;
    }
    return no;
}

void yf::VirtualDB::Frontend::scan(mp::Package &package, Z_APDU *apdu_req)
{
    yazpp_1::GDU ngdu(apdu_req);
    Z_ScanRequest *req = ngdu.get()->u.z3950->u.scanRequest;
    std::string vhost;
    mp::odr odr;

    std::list<std::string> databases;
    int i;
    for (i = 0; i<req->num_databaseNames; i++)
        databases.push_back(req->databaseNames[i]);

    BackendPtr b;
    // pick up any existing backend with a database match
    std::list<BackendPtr>::const_iterator map_it;
    map_it = m_backend_list.begin();
    for (; map_it != m_backend_list.end(); map_it++)
    {
        BackendPtr tmp = *map_it;
        if (mp::util::match(tmp->m_frontend_databases, databases))
            break;
    }
    if (map_it != m_backend_list.end())
        b = *map_it;
    if (!b)  // no backend yet. Must create a new one
    {
        int error_code;
        std::string addinfo;
        b = new_backend(databases, package, error_code, addinfo);
        if (!b)
        {
            // did not get a backend (unavailable somehow?)
            Z_APDU *apdu =
                odr.create_scanResponse(
                    apdu_req, error_code, addinfo.c_str());
            package.response() = apdu;

            return;
        }
    }
    use_backend(b);
    // sending scan to backend
    Package scan_package(b->m_backend_session, package.origin());

    scan_package.copy_filter(package);

    // pick first targets spec and move the databases from it ..
    std::list<std::string>::const_iterator t_it = b->m_targets.begin();
    if (t_it != b->m_targets.end())
    {
        mp::util::set_databases_from_zurl(odr, *t_it,
                                                &req->num_databaseNames,
                                                &req->databaseNames);
    }

    scan_package.request() = ngdu;

    scan_package.move(b->m_route);

    if (scan_package.session().is_closed())
    {
        package.response() = scan_package.response();
        package.session().close();
        return;
    }
    package.response() = scan_package.response();
}


void yf::VirtualDB::add_map_db2targets(std::string db,
                                       std::list<std::string> targets,
                                       std::string route)
{
    m_p->m_maps.push_back(
        VirtualDB::Map(mp::util::database_name_normalize(db), targets, route));
}


void yf::VirtualDB::add_map_db2target(std::string db,
                                      std::string target,
                                      std::string route)

{
    m_p->m_maps.push_back(
        VirtualDB::Map(mp::util::database_name_normalize(db), target, route));
}

void yf::VirtualDB::process(mp::Package &package) const
{
    FrontendPtr f = m_p->get_frontend(package);

    Z_GDU *gdu = package.request().get();

    if (gdu && gdu->which == Z_GDU_Z3950 && gdu->u.z3950->which ==
        Z_APDU_initRequest && !f->m_is_virtual)
    {
        Z_InitRequest *req = gdu->u.z3950->u.initRequest;

        std::list<std::string> vhosts;
        mp::util::get_vhost_otherinfo(req->otherInfo, vhosts);

        if (vhosts.size() > 0 && m_p->pass_vhosts)
        {
            package.move();
        }
        else
        {
            f->m_init_gdu = gdu;

            mp::odr odr;
            Z_APDU *apdu = odr.create_initResponse(gdu->u.z3950, 0, 0);
            Z_InitResponse *resp = apdu->u.initResponse;

            int i;
            static const int masks[] = {
                Z_Options_search,
                Z_Options_present,
                Z_Options_namedResultSets,
                Z_Options_scan,
                -1
            };
            for (i = 0; masks[i] != -1; i++)
                if (ODR_MASK_GET(req->options, masks[i]))
                    ODR_MASK_SET(resp->options, masks[i]);

            static const int versions[] = {
                Z_ProtocolVersion_1,
                Z_ProtocolVersion_2,
                Z_ProtocolVersion_3,
                -1
            };
            for (i = 0; versions[i] != -1; i++)
                if (ODR_MASK_GET(req->protocolVersion, versions[i]))
                    ODR_MASK_SET(resp->protocolVersion, versions[i]);
                else
                    break;

            *resp->preferredMessageSize = *req->preferredMessageSize;
            *resp->maximumRecordSize = *req->maximumRecordSize;

            package.response() = apdu;
            f->m_is_virtual = true;
        }
    }
    else if (!f->m_is_virtual)
        package.move();
    else if (gdu && gdu->which == Z_GDU_Z3950)
    {
        Z_APDU *apdu = gdu->u.z3950;
        if (apdu->which == Z_APDU_initRequest)
        {
            mp::odr odr;

            package.response() = odr.create_close(
                apdu,
                Z_Close_protocolError,
                "double init");

            package.session().close();
        }
        else if (apdu->which == Z_APDU_searchRequest)
        {
            f->search(package, apdu);
        }
        else if (apdu->which == Z_APDU_presentRequest)
        {
            f->present(package, apdu);
        }
        else if (apdu->which == Z_APDU_scanRequest)
        {
            f->scan(package, apdu);
        }
        else if (apdu->which == Z_APDU_close)
        {
            if (f->relay_apdu(package, apdu) == 0)
            {
                mp::odr odr;

                package.response() = odr.create_close(
                    apdu, Z_Close_finished, "virt_db");

                package.session().close();
            }
        }
        else
        {
            mp::odr odr;

            package.response() = odr.create_close(
                apdu, Z_Close_protocolError,
                "unsupported APDU in filter_virt_db");

            package.session().close();
        }
    }
    m_p->release_frontend(package);
}

void mp::filter::VirtualDB::configure(const xmlNode * ptr, bool test_only,
                                      const char *path)
{
    for (ptr = ptr->children; ptr; ptr = ptr->next)
    {
        if (ptr->type != XML_ELEMENT_NODE)
            continue;
        if (!strcmp((const char *) ptr->name, "pass-vhosts"))
        {
            m_p->pass_vhosts = mp::xml::get_bool(ptr, false);
        }
        else if (!strcmp((const char *) ptr->name, "max-backends"))
        {
            int max = mp::xml::get_int(ptr, 0);
            if (max < 1)
                throw mp::filter::FilterException(
                    "Bad value for max-backends in virt_db filter");
            m_p->m_max_backends = max;
        }
        else if (!strcmp((const char *) ptr->name, "virtual"))
        {
            std::string database;
            std::list<std::string> targets;
            xmlNode *v_node = ptr->children;
            for (; v_node; v_node = v_node->next)
            {
                if (v_node->type != XML_ELEMENT_NODE)
                    continue;

                if (mp::xml::is_element_mp(v_node, "database"))
                    database = mp::xml::get_text(v_node);
                else if (mp::xml::is_element_mp(v_node, "target"))
                    targets.push_back(mp::xml::get_text(v_node));
                else
                    throw mp::filter::FilterException
                        ("Bad element "
                         + std::string((const char *) v_node->name)
                         + " in virtual section"
                            );
            }
            std::string route = mp::xml::get_route(ptr);

            VirtualDB::Map vmap(mp::util::database_name_normalize(database),
                                targets, route);
            m_p->m_maps.push_back(vmap);
        }
        else
        {
            throw mp::filter::FilterException
                ("Bad element "
                 + std::string((const char *) ptr->name)
                 + " in virt_db filter");
        }
    }
}

static mp::filter::Base* filter_creator()
{
    return new mp::filter::VirtualDB;
}

extern "C" {
    struct metaproxy_1_filter_struct metaproxy_1_filter_virt_db = {
        0,
        "virt_db",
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

