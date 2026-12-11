# This file is part of Metaproxy.
# Copyright (C) Index Data
# See the file LICENSE for details.

# Keep this list in step with check_PROGRAMS in src/Makefile.am.
TEST_PROGRAMS = \
    $(BINDIR)\test_boost_threads.exe \
    $(BINDIR)\test_filter1.exe \
    $(BINDIR)\test_filter2.exe \
    $(BINDIR)\test_filter_auth_simple.exe \
    $(BINDIR)\test_filter_backend_test.exe \
    $(BINDIR)\test_filter_bounce.exe \
    $(BINDIR)\test_filter_cql_rpn.exe \
    $(BINDIR)\test_filter_factory.exe \
    $(BINDIR)\test_filter_frontend_net.exe \
    $(BINDIR)\test_filter_http_client.exe \
    $(BINDIR)\test_filter_http_file.exe \
    $(BINDIR)\test_filter_http_rewrite1.exe \
    $(BINDIR)\test_filter_limit.exe \
    $(BINDIR)\test_filter_log.exe \
    $(BINDIR)\test_filter_multi.exe \
    $(BINDIR)\test_filter_present_chunk.exe \
    $(BINDIR)\test_filter_query_rewrite.exe \
    $(BINDIR)\test_filter_record_transform.exe \
    $(BINDIR)\test_filter_rewrite.exe \
    $(BINDIR)\test_filter_session_shared.exe \
    $(BINDIR)\test_filter_sort.exe \
    $(BINDIR)\test_filter_sru_to_z3950.exe \
    $(BINDIR)\test_filter_virt_db.exe \
    $(BINDIR)\test_filter_z3950_client.exe \
    $(BINDIR)\test_filter_zoom.exe \
    $(BINDIR)\test_html_parser.exe \
    $(BINDIR)\test_package1.exe \
    $(BINDIR)\test_pipe.exe \
    $(BINDIR)\test_router_flexml.exe \
    $(BINDIR)\test_ses_map.exe \
    $(BINDIR)\test_session1.exe \
    $(BINDIR)\test_session2.exe \
    $(BINDIR)\test_sru_util.exe \
    $(BINDIR)\test_thread_pool_observer.exe \
    $(BINDIR)\test_util.exe \
    $(BINDIR)\test_xmlutil.exe

# Build the application first to make its runtime DLLs available to tests.
testprog: all $(TEST_PROGRAMS)

$(TEST_PROGRAMS): $(PROJECT_DLL_OBJS) $(WINDIR)\tests.mak

# Compile directly from C++ so clean builds need only one inference rule.
{$(SRCDIR)}.cpp{$(BINDIR)}.exe:
	$(CPP) $(COPT) $<
	$(LINK) $(LNKOPT) $(PROG_LINK_OPTIONS) $(LINK_LIBS) \
		$(PROJECT_DLL_OBJS) $(OBJDIR)\$(@B).obj /out:$@

# Run from src/ to match Automake's working directory. Report all failures,
# including crashes and missing DLLs, and return a failing exit status.
check: testprog
	set PATH=$(BOOST_BINPATH);$(LIBXML2_BINPATH);$(LIBXSLT_BINPATH);$(YAZ_DIR)\bin;$(PATH)
	"$(TCL)" "$(WINDIR)\run-tests.tcl" "$(SRCDIR)" $(TEST_PROGRAMS)

test: check
