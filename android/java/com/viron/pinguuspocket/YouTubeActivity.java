package com.viron.pinguuspocket;

// YOUTUBE inside Pinguus Pocket (phone): the video plays here, in Pocket's own player,
// while GrabService records the screen and the sound (Pocket's own sound can always be
// recorded, unlike the YouTube app's). STOP + ADD TO PAD ends the grab: the clip goes to a pad.

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.os.Bundle;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.webkit.WebChromeClient;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

public class YouTubeActivity extends Activity {
    private WebView web;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        String url = getIntent().getStringExtra("url");
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.BLACK);

        LinearLayout bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setBackgroundColor(Color.rgb(30, 30, 38));
        bar.setPadding(16, 8, 16, 8);
        TextView hint = new TextView(this);
        hint.setText("GRABBING: play the video (sound up), then STOP");
        hint.setTextColor(Color.rgb(255, 210, 90));
        hint.setTextSize(14);
        bar.addView(hint, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        Button stop = new Button(this);
        stop.setText("STOP + ADD TO PAD");
        stop.setTextColor(Color.WHITE);
        stop.setBackgroundColor(Color.rgb(220, 50, 70));
        stop.setOnClickListener(v -> stopAndBack());
        bar.addView(stop);
        root.addView(bar, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        web = new WebView(this);
        WebSettings s = web.getSettings();
        s.setJavaScriptEnabled(true);
        s.setDomStorageEnabled(true);
        s.setMediaPlaybackRequiresUserGesture(false);
        web.setWebViewClient(new WebViewClient());
        web.setWebChromeClient(new WebChromeClient());
        web.setBackgroundColor(Color.BLACK);
        root.addView(web, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
        setContentView(root);
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION);
        if (url != null) web.loadUrl(url);
    }
    private void stopAndBack() {
        if (GrabService.running != null) startService(new Intent(this, GrabService.class).setAction(GrabService.STOP));
        startActivity(new Intent(this, PocketActivity.class).addFlags(Intent.FLAG_ACTIVITY_REORDER_TO_FRONT));
        finish();
    }
    @Override public void onBackPressed() { stopAndBack(); }
    @Override protected void onDestroy() { if (web != null) { web.stopLoading(); web.destroy(); web = null; } super.onDestroy(); }
}
