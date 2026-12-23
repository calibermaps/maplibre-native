package org.maplibre.android.testapp.maps

import androidx.test.internal.runner.junit4.AndroidJUnit4ClassRunner
import androidx.test.rule.ActivityTestRule
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import org.maplibre.android.AppCenter
import org.maplibre.android.testapp.activity.espresso.DeviceIndependentTestActivity
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * Tests MapLibreMap.terrainFetchesTilesAhead, the Android counterpart of iOS
 * terrainFetchesTilesAhead: off until set, and read back from core as set.
 */
@RunWith(AndroidJUnit4ClassRunner::class)
class TerrainFetchAheadTest : AppCenter() {

    @Rule
    @JvmField
    var rule = ActivityTestRule(DeviceIndependentTestActivity::class.java)

    @Test
    fun testOffByDefaultAndReadsBackAsSet() {
        val latch = CountDownLatch(1)
        val seen = mutableListOf<Boolean>()
        rule.runOnUiThread {
            rule.activity.mapView.getMapAsync { map ->
                seen.add(map.terrainFetchesTilesAhead)
                map.terrainFetchesTilesAhead = true
                seen.add(map.terrainFetchesTilesAhead)
                map.terrainFetchesTilesAhead = false
                seen.add(map.terrainFetchesTilesAhead)
                latch.countDown()
            }
        }
        assertTrue(latch.await(30, TimeUnit.SECONDS))
        assertFalse(seen[0])
        assertTrue(seen[1])
        assertFalse(seen[2])
    }
}
