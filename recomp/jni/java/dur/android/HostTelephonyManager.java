package dur.android;

import android.content.Context;
import android.telephony.TelephonyManager;

/**
 * TelephonyManager of the host: a Windows PC is a device without a modem or SIM
 * card, and these are the answers Android gives on such a device (Wi-Fi-only
 * tablets): no phone type, SIM absent, empty operator and country strings,
 * unknown network type. Methods not overridden here run the framework's code,
 * which reaches the telephony service and fails as a Java exception.
 */
final class HostTelephonyManager extends TelephonyManager {
    HostTelephonyManager(Context context) {
        super(context);
    }

    @Override public int getPhoneType() { return PHONE_TYPE_NONE; }
    @Override public int getSimState() { return SIM_STATE_ABSENT; }
    @Override public int getSimState(int slotIndex) { return SIM_STATE_ABSENT; }
    @Override public boolean hasIccCard() { return false; }
    @Override public String getSimCountryIso() { return ""; }
    @Override public String getSimOperator() { return ""; }
    @Override public String getSimOperatorName() { return ""; }
    @Override public String getNetworkCountryIso() { return ""; }
    @Override public String getNetworkOperator() { return ""; }
    @Override public String getNetworkOperatorName() { return ""; }
    @Override public boolean isNetworkRoaming() { return false; }
    @Override public int getNetworkType() { return NETWORK_TYPE_UNKNOWN; }
    @Override public int getDataNetworkType() { return NETWORK_TYPE_UNKNOWN; }
    @Override public int getVoiceNetworkType() { return NETWORK_TYPE_UNKNOWN; }
    @Override public int getSimCarrierId() { return UNKNOWN_CARRIER_ID; }
    @Override public CharSequence getSimCarrierIdName() { return null; }
    @Override public boolean isVoiceCapable() { return false; }
    @Override public boolean isSmsCapable() { return false; }
    @Override public int getPhoneCount() { return 0; }
    @Override public int getActiveModemCount() { return 0; }
    @Override public int getSupportedModemCount() { return 0; }
    @Override public int getCallState() { return CALL_STATE_IDLE; }
    @Override public int getDataState() { return DATA_DISCONNECTED; }
    @Override public int getDataActivity() { return DATA_ACTIVITY_NONE; }
    @Override public boolean isDataEnabled() { return false; }
}
