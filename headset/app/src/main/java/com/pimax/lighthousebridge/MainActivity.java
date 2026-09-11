package com.pimax.lighthousebridge;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.TextView;

public final class MainActivity extends Activity {
    private static volatile MainActivity instance;
    private TextView statusText;
    private Button pairLeftButton;
    private Button pairRightButton;

    static MainActivity getInstance() {
        return instance;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        instance = this;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        setContentView(R.layout.activity_main);

        statusText = findViewById(R.id.statusText);
        pairLeftButton = findViewById(R.id.pairLeftButton);
        pairRightButton = findViewById(R.id.pairRightButton);

        findViewById(R.id.startButton).setOnClickListener(view -> send(BridgeService.ACTION_START));
        findViewById(R.id.stopButton).setOnClickListener(view -> send(BridgeService.ACTION_STOP));
        pairLeftButton.setOnClickListener(view -> send(BridgeService.ACTION_PAIR_LEFT));
        pairRightButton.setOnClickListener(view -> send(BridgeService.ACTION_PAIR_RIGHT));

        processCommand(getIntent());
        refreshStatus();
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        processCommand(intent);
        refreshStatus();
    }

    private void processCommand(Intent intent) {
        String command = intent == null ? null : intent.getStringExtra("command");
        if ("start".equalsIgnoreCase(command)) send(BridgeService.ACTION_START);
        if ("prepare".equalsIgnoreCase(command)) send(BridgeService.ACTION_PREPARE_ROUTE);
        if ("stop".equalsIgnoreCase(command)) send(BridgeService.ACTION_STOP);
        if ("pair-left".equalsIgnoreCase(command)) send(BridgeService.ACTION_PAIR_LEFT);
        if ("pair-right".equalsIgnoreCase(command)) send(BridgeService.ACTION_PAIR_RIGHT);
    }

    private void send(String action) {
        Intent intent = new Intent(this, BridgeService.class).setAction(action);
        if (BridgeService.ACTION_START.equals(action) || BridgeService.ACTION_PREPARE_ROUTE.equals(action))
            startForegroundService(intent);
        else startService(intent);
        statusText.postDelayed(this::refreshStatus, 250);
    }

    void refreshStatus() {
        runOnUiThread(() -> {
            BridgeService service = BridgeService.getInstance();
            if (service == null) {
                statusText.setText("Bridge stopped");
                pairLeftButton.setEnabled(false);
                pairRightButton.setEnabled(false);
            } else {
                statusText.setText(service.statusText());
                pairLeftButton.setEnabled(service.canPair("left"));
                pairRightButton.setEnabled(service.canPair("right"));
            }
        });
    }

    @Override
    protected void onDestroy() {
        if (instance == this) instance = null;
        super.onDestroy();
    }
}
