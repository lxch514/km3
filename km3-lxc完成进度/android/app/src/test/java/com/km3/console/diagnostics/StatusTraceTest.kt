package com.km3.console.diagnostics

import org.junit.Assert.*
import org.junit.Test

class StatusTraceTest {
    private val boot = "01234567-89ab-cdef-0123-456789abcdef"
    private val otherBoot = "aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee"
    private class Clock(var value: Long = 0, var broken: Boolean = false) {
        fun now(): Long { if (broken) error("SECRET_clock_failure"); return value }
    }
    private fun count(json: String, key: String): Long =
        Regex("\\\"$key\\\":([0-9]+)").findAll(json).last().groupValues[1].toLong()
    @Test fun oneHzWindowAndThreeDistinctStages() {
        val c = Clock(); val t = StatusTrace(c::now, boot)
        assertTrue(t.begin()); val g = t.connectionOpened()
        for (n in 1..5) {
            c.value = (n-1)*1000L
            val read = t.now(); c.value++
            t.decoded(boot, "$n", n.toLong(), read, g)
            c.value += 2; t.repository(boot, "$n", n.toLong(), StatusTrace.Repo.ACCEPTED)
            c.value += 3; t.composeCommitted(boot, "$n", n.toLong())
        }
        c.value = 5000; assertTrue(t.end())
        val json = t.publicJson()!!
        assertTrue(json.contains("\"elapsed_ms\":5000"))
        assertTrue(json.contains("\"decoded_interval_hz\":1.0"))
        assertTrue(json.contains("\"interval_count\":4,\"min_ms\":1000,\"max_ms\":1000,\"mean_ms\":1000.0,\"p95_ms\":1000"))
        assertTrue(json.contains("\"frame_read_ms\":0,\"app_decoded_ms\":1"))
        assertTrue(json.contains("\"repository_ms\":3,\"status_compose_commit_ms\":6"))
        for (k in listOf("app_decoded", "repository_accepted", "status_compose_committed")) assertEquals(5, count(json,k))
        c.value = 90000; assertEquals(json, t.publicJson())
        println("PUBLIC_JSON:$json")
    }
    @Test fun rtSequenceStepTwoDoesNotMeanMissingReport() {
        val c=Clock();val t=StatusTrace(c::now,boot);t.begin();val g=t.connectionOpened()
        for(n in 0..30) { c.value=n*1000L;t.decoded(boot,"${44894+n*2}",n.toLong(),c.value,g) }
        val j=t.publicJson()!!
        assertEquals(31,count(j,"app_decoded")); assertEquals(30,count(j,"source_nonunit_steps"))
        assertTrue(j.contains("\"decoded_interval_hz\":1.0"));assertFalse(j.contains("missing_samples"))
    }
    @Test fun emptyAndSingleSampleHaveNoInventedRate() {
        val c=Clock(); val t=StatusTrace(c::now,boot)
        assertNull(t.publicJson()); assertFalse(t.end()); assertTrue(t.begin()); assertFalse(t.begin())
        assertTrue(t.publicJson()!!.contains("\"decoded_interval_hz\":null"))
        t.decoded(boot,"1",1,0,t.connectionOpened())
        assertTrue(t.publicJson()!!.contains("\"decoded_interval_hz\":null"))
    }
    @Test fun duplicateOutOfOrderAndSourceDeltaAreDistinct() {
        val t=StatusTrace({1000},boot); t.begin(); val g=t.connectionOpened()
        listOf("1","1","4","2").forEachIndexed { i,s -> t.decoded(boot,s,i.toLong(),999,g) }
        t.repository(boot,"1",0,StatusTrace.Repo.ACCEPTED)
        t.repository(boot,"1",1,StatusTrace.Repo.NON_INCREASING)
        t.repository(boot,"4",2,StatusTrace.Repo.ACCEPTED)
        t.repository(boot,"2",3,StatusTrace.Repo.NON_INCREASING)
        val j=t.publicJson()!!
        assertEquals(1,count(j,"duplicate")); assertEquals(1,count(j,"out_of_order"))
        assertEquals(1,count(j,"source_nonunit_steps")); assertEquals(3,count(j,"source_seq_advance_total"))
        assertEquals(2,count(j,"repository_accepted")); assertTrue(j.contains("\"source_seq_delta\":\"3\""))
    }
    @Test fun boundedReportsEventsAndSegmentsExposeLoss() {
        val t=StatusTrace({1},boot); t.begin()
        repeat(100) { i ->
            val g=t.connectionOpened(); val b="00000000-0000-0000-0000-${(i+1).toString().padStart(12,'0')}"
            t.decoded(b,"${i+1}",i.toLong(),0,g);t.connectionClosed(g)
        }
        t.repository(boot,"1",0,StatusTrace.Repo.ACCEPTED)
        val j=t.publicJson()!!
        assertEquals(64,Regex("\\\"ordinal\\\":").findAll(j).count())
        assertEquals(16,Regex("\\\"event\\\":").findAll(j).count())
        assertEquals(36,count(j,"reports_overwritten")); assertEquals(184,count(j,"connection_events_overwritten"))
        assertEquals(92,count(j,"boot_history_evicted")); assertEquals(1,count(j,"unmatched_stage_dropped"))
    }
    @Test fun reconnectionBootAndProcessIdentityRemainExplicit() {
        val t=StatusTrace({0},boot);t.begin();val g1=t.connectionOpened()
        t.decoded(boot,"9",1,0,g1);t.connectionClosed(g1)
        val g2=t.connectionOpened();t.decoded(boot,"1",2,0,g2)
        t.decoded(otherBoot,"1",3,0,g2);t.decoded(boot,"10",4,0,g2)
        val j=t.publicJson()!!
        assertEquals(2,count(j,"boot_changes"));assertEquals(1,count(j,"out_of_order"))
        assertTrue(j.contains("\"current_connection_generation\":2"))
        assertTrue(j.contains("\"trace_uuid\":\"$boot\""))
        assertTrue(StatusTrace({0},otherBoot).run { begin();publicJson()!! }.contains("\"trace_uuid\":\"$otherBoot\""))
        t.end();t.begin();t.decoded(boot,"11",5,0,g2)
        assertEquals(1,count(t.publicJson()!!,"app_decoded"))
        assertTrue(t.publicJson()!!.contains("\"lifetime_counts\":{\"app_decoded\":5"))
        assertTrue(t.publicJson()!!.contains("\"window_id\":2"))
    }
    @Test fun invalidAndUnknownStringsNeverEscape() {
        val t=StatusTrace({0},"SECRET_trace_id");t.begin();val g=t.connectionOpened()
        listOf(null,"", "0","-1","01","18446744073709551616","SECRET_password").forEachIndexed { i,q ->
            t.decoded("SECRET_payload_$i",q,i.toLong(),0,g)
            t.repository("SECRET_payload_$i",q,i.toLong(),StatusTrace.Repo.RETIRED_BOOT)
        }
        t.decoded(boot,"18446744073709551615",99,0,g)
        val j=t.publicJson()!!
        assertFalse(j.contains("SECRET")); assertEquals(7,count(j,"invalid_id"))
        assertTrue(j.contains("\"sample_seq\":\"18446744073709551615\""))
        assertTrue(j.contains("\"trace_uuid\":null")); println("PUBLIC_JSON:$j")
    }
    @Test fun failuresAreContainedAndDoNotStoreExceptionText() {
        val c=Clock();val t=StatusTrace(c::now,boot);t.begin();val g=t.connectionOpened()
        c.broken=true
        assertNull(t.now());assertNull(t.connectionOpened())
        t.connectionClosed(g); t.decoded(boot,"1",0,0,g)
        assertNull(t.publicJson());assertFalse(t.end())
        c.broken=false
        t.decoded(boot,"1",1,0,g);c.broken=true
        t.repository(boot,"1",1,StatusTrace.Repo.ACCEPTED); t.composeCommitted(boot,"1",1)
        c.broken=false
        val j=t.publicJson()!!
        assertEquals(8,count(j,"collection_failures"));assertFalse(j.contains("SECRET"))
        assertTrue(t.end())
    }
    @Test fun stageCorrelationAndUiConflationStayVisible() {
        val t=StatusTrace({10},boot);t.begin();val g=t.connectionOpened()
        for(n in 1..3) {t.decoded(boot,"$n",n.toLong(),0,g);t.repository(boot,"$n",n.toLong(),StatusTrace.Repo.ACCEPTED)}
        t.composeCommitted(boot,"3",3);t.composeCommitted(boot,"3",3)
        t.composeCommitted(boot,"99",99)
        val j=t.publicJson()!!
        assertEquals(3,count(j,"repository_accepted"));assertEquals(1,count(j,"status_compose_committed"))
        assertEquals(1,count(j,"compose_repeat_ignored"));assertEquals(1,count(j,"unmatched_stage_dropped"))
        t.end();t.decoded(boot,"4",4,0,g);assertEquals(j.replace("\"window_end_ms\":null","\"window_end_ms\":10").replace("\"window_end_connection_generation\":null","\"window_end_connection_generation\":1").replace("\"active\":true","\"active\":false"),t.publicJson())
    }
    @Test fun composeMayRaceRepositoryObservationWithoutLoss() {
        val t=StatusTrace({1},boot);t.begin();val g=t.connectionOpened()
        t.decoded(boot,"1",1,0,g);t.composeCommitted(boot,"1",1);t.repository(boot,"1",1,StatusTrace.Repo.ACCEPTED)
        assertEquals(1,count(t.publicJson()!!,"status_compose_committed"))
    }
    @Test fun sameMillisecondDuplicatesNeverGuessRepositoryOrComposeAttribution() {
        val t=StatusTrace({1},boot);t.begin();val g=t.connectionOpened()
        t.decoded(boot,"1",1,0,g);t.decoded(boot,"1",1,0,g)
        t.composeCommitted(boot,"1",1)
        t.repository(boot,"1",1,StatusTrace.Repo.ACCEPTED)
        t.repository(boot,"1",1,StatusTrace.Repo.NON_INCREASING)
        t.composeCommitted(boot,"1",1)
        val j=t.publicJson()!!
        assertEquals("ambiguous callback must not be assigned to either row",0,count(j,"repository_accepted"))
        assertEquals(0,count(j,"status_compose_committed"))
        assertEquals(4,count(j,"attribution_ambiguous_stage_dropped"))
    }
    @Test fun oldAcceptedAndNewPendingSameKeyAcrossReconnectPreservePastTruth() {
        val c=Clock();val t=StatusTrace(c::now,boot);t.begin();val g1=t.connectionOpened()
        t.decoded(boot,"1",1,0,g1);c.value=2;t.repository(boot,"1",1,StatusTrace.Repo.ACCEPTED)
        c.value=3;t.composeCommitted(boot,"1",1);t.connectionClosed(g1)
        val g2=t.connectionOpened();c.value=4;t.decoded(boot,"1",1,0,g2)
        c.value=5;t.repository(boot,"1",1,StatusTrace.Repo.ACCEPTED)
        c.value=6;t.composeCommitted(boot,"1",1)
        val j=t.publicJson()!!
        assertEquals("new ambiguous repository callback must not credit the new row",1,count(j,"repository_accepted"))
        assertEquals(1,count(j,"status_compose_committed"))
        val old=j.substringAfter("\"ordinal\":1").substringBefore("\"ordinal\":2")
        val fresh=j.substringAfter("\"ordinal\":2")
        assertTrue(old.contains("\"repository_ms\":2,\"status_compose_commit_ms\":3"))
        assertTrue(fresh.contains("\"repository_status\":null,\"repository_ms\":null,\"status_compose_commit_ms\":null"))
        assertEquals(2,count(j,"attribution_ambiguous_stage_dropped"))
    }
    @Test fun jitterStatisticsUseNearestRankP95WithoutHidingSlowIntervals() {
        val c=Clock();val t=StatusTrace(c::now,boot);t.begin();val g=t.connectionOpened()
        listOf(0L,1000L,1800L,3000L,5000L).forEachIndexed { i,at ->
            c.value=at;t.decoded(boot,"${i+1}",i.toLong(),at,g)
        }
        assertTrue(t.publicJson()!!.contains("\"interval_count\":4,\"min_ms\":800,\"max_ms\":2000,\"mean_ms\":1250.0,\"p95_ms\":2000"))
    }
    @Test fun hugeSourceAdvanceExposesCounterSaturation() {
        val t=StatusTrace({1},boot);t.begin();val g=t.connectionOpened()
        t.decoded(boot,"1",1,0,g);t.decoded(boot,"18446744073709551615",2,0,g)
        val j=t.publicJson()!!
        assertTrue(j.contains("\"source_seq_delta\":\"18446744073709551614\""))
        assertTrue(j.contains("\"counter_saturated\":true"))
    }
    @Test fun closedWindowFailureCountIsNotContaminatedByLaterCollectionFailure() {
        val c=Clock();val t=StatusTrace(c::now,boot);t.begin();t.end()
        c.broken=true;assertNull(t.now());c.broken=false
        val j=t.publicJson()!!
        assertTrue(j.contains("\"collection_failures\":1,\"window_collection_failures\":0"))
    }
    @Test fun exportPolicyRequiresEveryGuard() {
        for(debug in listOf(false,true)) for(enabled in listOf(false,true))
            for(role in listOf(null,"viewer","operator","admin","superadmin","SECRET_role"))
                assertEquals(debug && enabled && role in listOf("admin","superadmin"),StatusTrace.exportAllowed(debug,enabled,role))
    }
    @Test fun concurrentCollectionAndExportStayBounded() {
        val t=StatusTrace({100},boot);t.begin();val g=t.connectionOpened()
        val failure = java.util.concurrent.atomic.AtomicReference<Throwable?>(null)
        val threads=(0..3).map { worker -> Thread {
            try { repeat(200) { i ->
                val key=worker*200L+i+1;t.decoded(boot,"$key",key,0,g)
                t.repository(boot,"$key",key,StatusTrace.Repo.ACCEPTED)
                t.composeCommitted(boot,"$key",key);assertNotNull(t.publicJson())
            } } catch (e: Throwable) { failure.compareAndSet(null,e) }
        }.apply { start() } }
        threads.forEach { it.join() }; failure.get()?.let { throw it }; val j=t.publicJson()!!
        assertEquals(800,count(j,"app_decoded"));assertEquals(736,count(j,"reports_overwritten"))
        assertEquals(0,count(j,"collection_failures"));assertEquals(64,Regex("\\\"ordinal\\\":").findAll(j).count())
    }
}
