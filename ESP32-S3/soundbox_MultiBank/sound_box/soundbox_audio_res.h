#pragma once

// Base resource folder (English set)
#define RES_BASE_EN        "/spiffs/resource/VN"
#define RES_BASE_TIPS      RES_BASE_EN
#define RES_BASE_VOICE     RES_BASE_EN
#define RES_BASE_TTS

// Welcome
#define RES_TIP_WELCOME            RES_BASE_EN "/Welcome_to_Payvala.mp3"

// Optional combined amount files folder (not present by default)
#define RES_BASE_AMOUNT_COMB       RES_BASE_EN "/amounts"

// Tip prompts (mapped to closest available files)
#define RES_TIP_BUTTON             RES_BASE_TIPS "/Successful.mp3"
#define RES_TIP_NOTIFY             RES_BASE_TIPS "/received_thank_you.mp3"
#define RES_TIP_CONNECTED          RES_BASE_TIPS "/Connected_to_server.mp3"
#define RES_TIP_DISCONNECTED       RES_BASE_TIPS "/Server_disconnected.mp3"
#define RES_TIP_CHARGING           RES_BASE_TIPS "/Charging.mp3"
#define RES_TIP_CHARGED            RES_BASE_TIPS "/Charging_completed.mp3"
#define RES_TIP_BATTERY_LOW        RES_BASE_TIPS "/Low_bat_pl_charge_the_dev.mp3"

// Spoken prompts (English)
#define RES_VOICE_BATTERY          RES_BASE_VOICE "/Battery.mp3"
// No standalone "is" file in EN set; map to a short neutral prompt
#define RES_VOICE_IS               RES_BASE_VOICE "/pls_wait.mp3"
#define RES_VOICE_PERCENT          RES_BASE_VOICE "/Percent.mp3"
#define RES_VOICE_AMOUNT           RES_BASE_VOICE "/Rupees.mp3"
#define RES_VOICE_RECEIVED         RES_BASE_VOICE "/received_thank_you.mp3"
#define RES_VOICE_DOLLARS          RES_BASE_VOICE "/Rupee.mp3"

// Digits 0-9 (file names are numeric)
#define RES_VOICE_D0               RES_BASE_VOICE "/0.mp3"
#define RES_VOICE_D1               RES_BASE_VOICE "/1.mp3"
#define RES_VOICE_D2               RES_BASE_VOICE "/2.mp3"
#define RES_VOICE_D3               RES_BASE_VOICE "/3.mp3"
#define RES_VOICE_D4               RES_BASE_VOICE "/4.mp3"
#define RES_VOICE_D5               RES_BASE_VOICE "/5.mp3"
#define RES_VOICE_D6               RES_BASE_VOICE "/6.mp3"
#define RES_VOICE_D7               RES_BASE_VOICE "/7.mp3"
#define RES_VOICE_D8               RES_BASE_VOICE "/8.mp3"
#define RES_VOICE_D9               RES_BASE_VOICE "/9.mp3"

// Helper to map a single digit to path
static inline const char *res_digit_path(int d) {
    switch (d) {
        case 0: return RES_VOICE_D0;
        case 1: return RES_VOICE_D1;
        case 2: return RES_VOICE_D2;
        case 3: return RES_VOICE_D3;
        case 4: return RES_VOICE_D4;
        case 5: return RES_VOICE_D5;
        case 6: return RES_VOICE_D6;
        case 7: return RES_VOICE_D7;
        case 8: return RES_VOICE_D8;
        case 9: return RES_VOICE_D9;
        default: return RES_VOICE_D0;
    }
}


#define    TTS_ID_CONNECT_NETWORK_FAIL    RES_BASE_TTS "23.mp3"  //"联网失败"                        //1
#define    TTS_ID_NETWORK_DISCONNECT      RES_BASE_TTS "28.mp3"   //"网络断开，请检查移动网络"  //1

#define    TTS_ID_NO_NETWORK_SUCCESS      RES_BASE_TTS "21.mp3"   //未配置WiFi、未插入SIM卡
#define    TTS_ID_SET_NETWORK_SUCCESS      RES_BASE_TTS "NULL.mp3"   //已配置WiFi、插入SIM
#define    TTS_ID_CONNECT_NETWORK_SUCCESS      RES_BASE_TTS "22.mp3"   //联网成功
#define    TTS_ID_CONNECTING_SERVER      RES_BASE_TTS "29.mp3"   //尝试连接服务器
#define    TTS_ID_CONNECT_SERVER_SUCCESS      RES_BASE_TTS "30.mp3"   //连接服务器成功

#define    TTS_ID_CHANGE_WIFI      RES_BASE_TTS "19.mp3"   //change to wifi
#define    TTS_ID_CHANGE_4G      RES_BASE_TTS "18.mp3"   //change to 4G

#define    TTS_ID_4G_CONNECT   RES_BASE_TTS "12.mp3"
#define    TTS_ID_WIFI_CONNECT   RES_BASE_TTS "16.mp3"

#define    TTS_ID_WIFI_APCONFIG   RES_BASE_TTS "14.mp3"
#define    TTS_ID_WIFI_SMARTCONFIG   RES_BASE_TTS "13.mp3"

#define    TTS_ID_CHANGE_VIETNAMESE   RES_BASE_TTS "52.mp3"
#define    TTS_ID_CHANGE_ENGLISH   RES_BASE_TTS "52.mp3"

#define    TTS_ID_BAND_SUCCESS  RES_BASE_TTS "55.mp3"      //绑定成功，开始使用网络支付
#define    TTS_ID_BAND_LIFT  RES_BASE_TTS "57.mp3"      //已解除绑定

#define    TTS_ID_CONNECT_SERVER_FAIL  RES_BASE_TTS "31.mp3"  //"服务器连接失败"                     //1
#define    TTS_ID_SERVER_DISCONNECT    RES_BASE_TTS "32.mp3" //"服务器断开"                         //0

#define    TTS_ID_VOLUME_UP  RES_BASE_TTS "48.mp3"       //"音量加"                                       //1
#define    TTS_ID_VOLUME_DOWN  RES_BASE_TTS "49.mp3"     //"音量减"                                     //1
#define    TTS_ID_VOLUME_MAX  RES_BASE_TTS "50.mp3"      //"最大音量"                                    //1
#define    TTS_ID_VOLUME_MIN  RES_BASE_TTS "51.mp3"      //"最小音量"                                    //1

#define    TTS_ID_BATTERY_NOW      RES_BASE_TTS "15.mp3"     //"当前电量"       //1
#define    TTS_ID_BATTERY_10       RES_BASE_TTS "34.mp3"     //"当前电量，百分之十 "//1
#define    TTS_ID_BATTERY_20       RES_BASE_TTS "35.mp3"     //"当前电量，百分之二十" //1
#define    TTS_ID_BATTERY_30       RES_BASE_TTS "36.mp3"     //"当前电量，百分之三十"  //1
#define    TTS_ID_BATTERY_40       RES_BASE_TTS "37.mp3"     //"当前电量，百分之四十"  //1
#define    TTS_ID_BATTERY_50       RES_BASE_TTS "38.mp3"     //"当前电量，百分之五十"  //1
#define    TTS_ID_BATTERY_60       RES_BASE_TTS "39.mp3"     //"当前电量，百分之六十"  //1
#define    TTS_ID_BATTERY_70       RES_BASE_TTS "40.mp3"     //"当前电量，百分之七十"  //1
#define    TTS_ID_BATTERY_80       RES_BASE_TTS "41.mp3"     //"当前电量，百分之八十"  //1
#define    TTS_ID_BATTERY_90       RES_BASE_TTS "42.mp3"     //"当前电量，百分之九十"  //1
#define    TTS_ID_BATTERY_100      RES_BASE_TTS "43.mp3"     //"当前电量，百分之一百"  //1
#define    TTS_ID_BATTERY_LOW      RES_BASE_TTS "33.mp3"     //"电量低请充电"  //1
#define    TTS_ID_START_CHARGING   RES_BASE_TTS "45.mp3"     //"开始充电"     //1
#define    TTS_ID_FINISH_CHARGING  RES_BASE_TTS "46.mp3"     //"结束充电"  //1
#define    TTS_ID_FULL_CHARGING    RES_BASE_TTS "47.mp3"     //"电量充满  //1

#define    TTS_ID_DOT  ",  "

#define    TTS_ID_NETWORK_STATUS_GOOD        RES_BASE_TTS "24.mp3"       //"网络良好" //0
#define    TTS_ID_NETWORK_STATUS_SOSO        RES_BASE_TTS "25.mp3"       //"网络一般" //0
#define    TTS_ID_NETWORK_STATUS_POOR        RES_BASE_TTS "26.mp3"       //"网络不佳" //0
#define    TTS_ID_NETWORK_STATUS_POOR_ALERT  RES_BASE_TTS "27.mp3"       //"网络不佳，请移至信号良好的位置"//0

#define    TTS_ID_WIFI_STATUS_GOOD        RES_BASE_TTS "83.mp3"       //"网络良好" //0
#define    TTS_ID_WIFI_STATUS_SOSO        RES_BASE_TTS "82.mp3"       //"网络一般" //0
#define    TTS_ID_WIFI_STATUS_POOR        RES_BASE_TTS "84.mp3"       //"网络不佳" //0

#define    TTS_ID_NETWORK_WIFI_CONNECTING    RES_BASE_TTS "NULL.mp3"       //"开始连接WiFi"//1

#define    TTS_ID_SYSTEM_POWER_ON      RES_BASE_TTS "10.mp3"     //"欢迎使用福祥一支付收款，联网中，请稍候"//1
#define    TTS_ID_SYSTEM_TO_POWER_OFF  RES_BASE_TTS "11.mp3"     //"正在关机，农商银行期待您再次使用"//1
#define    TTS_ID_SYSTEM_TO_REBOOT     RES_BASE_TTS "NULL.mp3"//0
#define    TTS_ID_SYSTEM_OTA_UPDATING  RES_BASE_TTS "7.mp3"     //"系统升级，请稍后"//1
#define    TTS_ID_SYSTEM_OTA_SUCCESS   RES_BASE_TTS "8.mp3"     //"系统升级，成功，关机重启音箱后生效"//1
#define    TTS_ID_SYSTEM_OTA_FAIL      RES_BASE_TTS "9.mp3"     //"系统升级，失败，请重试"//1

#define    TTS_ID_MONEY_RECE         RES_BASE_TTS "1.mp3"      //收款
#define    TTS_ID_MONEY_DONG         RES_BASE_TTS "58.mp3"     //盾
#define    TTS_ID_MONEY_THOUSAND     RES_BASE_TTS "43.mp3"     //千
#define    TTS_ID_MONEY_TEN          RES_BASE_TTS "72.mp3"     //十 Mươi
#define    TTS_ID_MONEY_HUNDRED      RES_BASE_TTS "73.mp3"     //百
#define    TTS_ID_MONEY_THOUSAND_2      RES_BASE_TTS "74.mp3"     //千
#define    TTS_ID_MONEY_MILLION      RES_BASE_TTS "75.mp3"     //百万
#define    TTS_ID_MONEY_BILLION      RES_BASE_TTS "76.mp3"     //十亿
#define    TTS_ID_MONEY_TRILLION      RES_BASE_TTS "77.mp3"     //兆（千亿）

#define    TTS_ID_MONEY_0      RES_BASE_TTS "59.mp3"     //0
#define    TTS_ID_MONEY_1      RES_BASE_TTS "60.mp3"     //1  Một
#define    TTS_ID_MONEY_1_1      RES_BASE_TTS "61.mp3"     //1 Mốt
#define    TTS_ID_MONEY_2      RES_BASE_TTS "62.mp3"     //2
#define    TTS_ID_MONEY_3      RES_BASE_TTS "63.mp3"     //3
#define    TTS_ID_MONEY_4      RES_BASE_TTS "64.mp3"     //4
#define    TTS_ID_MONEY_5      RES_BASE_TTS "65.mp3"     //5  Năm
#define    TTS_ID_MONEY_5_1      RES_BASE_TTS "66.mp3"     //5 lăm
#define    TTS_ID_MONEY_6      RES_BASE_TTS "67.mp3"     //6
#define    TTS_ID_MONEY_7      RES_BASE_TTS "68.mp3"     //7
#define    TTS_ID_MONEY_8      RES_BASE_TTS "69.mp3"     //8
#define    TTS_ID_MONEY_9      RES_BASE_TTS "70.mp3"     //9
#define    TTS_ID_MONEY_10      RES_BASE_TTS "71.mp3"     //10
#define    TTS_ID_MONEY_and      RES_BASE_TTS "78.mp3"     //and

#define    TTS_ID_LOCK_CARD      RES_BASE_TTS "78.mp3"     //LOCK_CARD

#define    TTS_ID_FACTORY_MODE      RES_BASE_TTS "NULL.mp3"//0


#define    TTS_ID_ERROR_DATA_FORTMAT      RES_BASE_TTS "NULL.mp3"//0
#define    TTS_ID_NO_SIM      RES_BASE_TTS "80.mp3"//1请插物联网卡
#define    TTS_ID_NO_MEMOY      RES_BASE_TTS "81.mp3"//1请插物联网卡

#define    TTS_ID_SECTBOOT_CODE      RES_BASE_TTS "54.mp3"//验证码是
