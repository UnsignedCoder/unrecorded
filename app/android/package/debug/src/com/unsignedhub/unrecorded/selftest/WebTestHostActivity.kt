package com.unsignedhub.unrecorded.selftest

import android.app.Activity
import android.os.Bundle
import android.widget.TextView
import com.unsignedhub.unrecorded.FallbackPlayer

/**
 * Debug builds only: hosts the fallback WebView with the same lifecycle calls MainActivity makes,
 * without starting Qt, for the WebView self-test and the sign-in spike (ADR-0348).
 */
class WebTestHostActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val text = TextView(this)
        text.text = "Unrecorded WebView test host"
        setContentView(text)
        FallbackPlayer.attach(this)
    }

    override fun onStart() {
        super.onStart()
        FallbackPlayer.setVisible(this, true)
    }

    override fun onStop() {
        FallbackPlayer.setVisible(this, false)
        super.onStop()
    }

    override fun onDestroy() {
        FallbackPlayer.detach(this)
        super.onDestroy()
    }
}
