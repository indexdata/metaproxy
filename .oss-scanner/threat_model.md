# Threat model

## What this project does and where untrusted input enters
Metaproxy is a modular Z39.50/SRU router, proxy, and metasearcher built on
YAZ and YAZ++. It accepts requests from clients, processes them through
configured filter chains, and communicates with backend services. It also
handles HTTP, including SRU requests and responses.

Treat clients and backend servers as potentially malicious. All remote
input is untrusted: protocol messages, HTTP paths, headers and bodies,
queries, database and result set names, authentication fields, record
contents, diagnostics, and result counts. Responses from a configured
backend remain untrusted even when the backend address is trusted.

Local XML configuration, command-line arguments, routing rules, credentials,
stylesheets, transformation rules, and configured CGI programs are trusted.
Remote data processed under that configuration remains untrusted.

## Components that matter most / least
The highest priority is src/filter_frontend_net.cpp. Start with connection
acceptance, request dispatch, session and connection lifetimes, queued
requests and responses, timeouts, disconnects, and shutdown. Pay particular
attention to interactions with src/thread_pool_observer.cpp, Package and
Session objects, and the YAZ++ socket and PDU association APIs. Exercise
multiple requests, concurrent connections, and peers disconnecting while
work is queued or running.

Follow remote input through the configured filter chain. Other important
components include backend communication in filter_z3950_client.cpp,
filter_zoom.cpp, and filter_http_client.cpp; session sharing and multi-target
processing; SRU-to-Z39.50 conversion; query and record transformations;
HTTP parsing and rewriting; and result set and record handling. Audit both
client-request and backend-response processing.

The lowest priority is src/filter_cgi.cpp. It remains in scope for issues
triggered by remote input with trusted CGI configuration, but prioritize
frontend_net and the other network processing paths first. Executing a
program explicitly selected by trusted local configuration is expected
behavior.

Prioritize out-of-bounds reads and writes, use-after-free, double-free,
and length or integer handling errors that cause unsafe memory access.
Also examine remotely triggered races, unbounded resource retention, and
authentication or access-control bypasses in configured filter chains.
Demonstrate the supported configuration and remote input that reach the
affected code; distinguish intended proxy behavior from a security failure.

YAZ and YAZ++ are enrolled separately. Focus on Metaproxy and its use of
their APIs; identify root causes wholly within those libraries as dependency
issues.

## How to exercise it
Run make check in /src. Tests live in src/, including
test_filter_frontend_net, test_thread_pool_observer, test_filter_multi,
test_filter_z3950_client, test_filter_sru_to_z3950, and tests for sessions,
packages, query rewriting, record transformation, and HTTP rewriting.
Configuration examples are in etc/, and filter documentation is in doc/.

For a local network entry point, run from /src:

    src/metaproxy -X -c etc/config0.xml

This example listens on port 9070 and uses the built-in backend_test filter,
so it needs no external backend. Use /opt/yaz/client/yaz-client against
localhost:9070 for Z39.50 traffic. Use etc/config-sru-to-z3950.xml for a
configuration with SRU conversion; select database test to use its built-in
backend. Its Default database uses a separate backend on localhost:9999.
Inspect the configuration for its listener address before connecting.

The YAZ and YAZ++ sources and builds are retained at /opt/yaz and
/opt/yazpp. For backend-response testing, use local peers such as
/opt/yaz/ztest/yaz-ztest, or a controlled local server returning malformed
responses. Route examples that name public servers to local peers when
testing offline.

## How you rate severity
Remote input causing use-after-free, double-free, out-of-bounds memory
access, or repeatable memory leaks is the highest priority. Assess severity
using demonstrated reachability and impact, including whether authentication
is required and whether the effect crosses sessions or affects other users.
Remote crashes, deadlocks, and resource exhaustion affecting service
availability are also relevant.

## Anything to leave alone
Issues requiring malicious local configuration, stylesheets, transformation
rules, command-line arguments, or installed modules are out of scope unless
untrusted remote data can trigger them under trusted local configuration.
Third-party CGI program internals are outside this project's scope.
