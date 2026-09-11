package com.pimax.lighthousebridge;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.os.Build;

public final class CommandReceiver extends BroadcastReceiver {
    public static final String ACTION_COMMAND = "com.pimax.lighthousebridge.COMMAND";

    @Override
    public void onReceive(Context context, Intent intent) {
        if (intent == null || !ACTION_COMMAND.equals(intent.getAction())) return;
        String command = intent.getStringExtra("command");
        String serviceAction;
        if ("start".equals(command)) serviceAction = BridgeService.ACTION_START;
        else if ("prepare".equals(command)) serviceAction = BridgeService.ACTION_PREPARE_ROUTE;
        else if ("stop".equals(command)) serviceAction = BridgeService.ACTION_STOP;
        else if ("pair-left".equals(command)) serviceAction = BridgeService.ACTION_PAIR_LEFT;
        else if ("pair-right".equals(command)) serviceAction = BridgeService.ACTION_PAIR_RIGHT;
        else return;

        Intent service = new Intent(context, BridgeService.class).setAction(serviceAction);
        if ((BridgeService.ACTION_START.equals(serviceAction) ||
                BridgeService.ACTION_PREPARE_ROUTE.equals(serviceAction)) &&
                Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            context.startForegroundService(service);
        } else {
            context.startService(service);
        }
    }
}
