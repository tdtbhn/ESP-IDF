# 1 Gọi API Get Token Pair Device
Dùng để tạo lấy token, DeviceID, paair IoT
chu ky 5s: timeout 3 phut
GET https://7ec554a9-0520-412c-aa2a-87a49f36b2a9.mock.pstmn.io/api/virtual-devices/device-request ->
Headers: API Key
+ kem UID device
Response:
OK
{
    "status": 0,
    "message": null,
    "data": {
        "created": 1741885501444,
        "active": 1,
        "id": 1,
        "iotDeviceName": "ONEFinance_ioPt_1741885500131",
        "iotDeviceType": 1,
        "iotDeviceId": "Sb128438b-cacf-47f5-908a-91970bd3755c",
        "iotToken": "eyJhbGciOiJIUzI1NiJ9.eyJqdGkiOiJ0ay05MzNjOTc2NS0zMjI2LTQ1NWYtYjgzOS0zZWNhODYxZTBlZTkiLCJleHAiOjE3NzQyNDM1MDd9.rwvqdW2vqmVByDn3xI2dbeXe4oZJXdwhuqeFgLBBo2A",
        "expiredDate": 1774243507918,
        "appName": "main-ONE_Finance_DEV",
        "iotRefreshToken": "eyJhbGciOiJIUzI1NiJ9.eyJqdGkiOiJ0ay1hYTZjODQxMi1hNTFmLTRmMjAtODdlZS04ZDQ4ODc2MDYwODEiLCJleHAiOjE3NzQyNDM1MDd9.wUPVUZPFhaiKRbUY0zuTP05eSrtj3uX1R4jVKsHuo5s",
        "uid": "123456789ABCD"
    },
    "description": null
}
ERROR:
{
    "status": 1,
    "message": "onefinance.error.uid_does_not_match",
    "data": null,
    "description": "UID của thiết bị này chưa được cấp IoT Device"
}
1: lỗi
0: Thành công
# 2 bản tin paymentSpeaker connected 
{
  "deviceId": "S91946ca2-a01a-4439-bfb0-d9a72e855022",
  "deviceName": "ONEHome_VirtualDevice_tOkx_1741885500131",
  "status": "connected",
  "uid":"130284613000003246f282a514111",
  "macWifi":"24:6f:28:2a:51:40",
  "wifiSsid":"SmartHome"
  "firmwareVersion": "1.0.0",
  "ipLocal":"192.168.77.140",
  "volumeSpeaker":1
  "cellularBrand":"Vinaphone",
  "batterPer"20,
  "Model:"PlaymentSpeaker01",
  "buildTime": "1734693161",
  "resetFactory":"0",
}



"deviceId": deviceId IoT
"deviceName": deviceName IoT
"uid": ma uid thiet bi loa
"volumeSpeaker":am luong loa: 1->10
"cellularBrand": Ten mang di dong su dung
"batterPer": phan tram pin 0-100

# 3 Thông báo biến động số dư BE->Loa qua kênh command
{
  "typeMessage": "control",
  "dataMessage": {
    "properties": {
      "command": "playSpeaker",
      "data": 
          {
              "id": "49682",
              "bankBrandName": "Vietcombank",
              "accountNumber": "0071000888888",
              "transactionDate": "2023-05-05 19:59:48",
              "transferType":"in",
              "transferAmount":2277000,  
              "transactionContent": "chuyen tien mua iphone",
              "referenceCode":"MBVCB.3278907687"          
          }
      }
  }
}


"typeMessage": control/commission
"command": "playSpeaker/requestUpdatePaymentSpeaker/removePaymentSpeaker/refeshToken(check lại chuẩn GW)

telemetry:
  "typeMessage": "getData/updateData

"id": ID giao dịch trên BE gen
"bankBrandName": Brand name của ngân hàng
"accountNumber": Số tài khoản ngân hàng
"transactionDate": Thời gian xảy ra giao dịch phía ngân hàng (YY:MM:D H:M:S)
"transferType": Loại giao dịch. in là tiền vào, out là tiền ra
"transferAmount": Số tiền giao dịch
"transactionContent":  Nội dung chuyển khoản
"referenceCode":Mã tham ngan hang (khong co null)

response: GW to BE

{
  "typeMessage": "control",
  "dataMessage": {
    "properties": {
      "command": "playSpeaker",
      "status": "success",
      "errorCode": null,
      "data": 
          [
              "requestId": "49682",
              "bankBrandName": "Vietcombank",
              "accountNumber": "0071000888888",
              "transactionDate": "2023-05-05 19:59:48",
              "transferType":"in",
              "transferAmount":2277000,  
              "transactionContent": "chuyen tien mua iphone",
              "referenceCode":"MBVCB.3278907687"          
          ]
      }
  }
}

"status": Thanh cong:success",That bai error
"errorCode": Ma Loi
# 4 Get 5 giao dịch gần nhất Loa -> BE
request
{
  "typeMessage": "getData",
  "dataMessage": {
    "connectivityType": "cellular",
    "properties": {
      "command": "transactionsHistory",
      "data": {
        "numCount": 5,
        "transactionId":null
      }
    }
  }
}

reponse BE:


{
  "typeMessage": "control",
  "dataMessage": {
    "properties": {
      "command": "playSpeaker",
        "data": [
            {
                "requestId": "49685",
                "bankBrandName": "Vietcombank",
                "accountNumber": "0071000888888",
                "transactionDate": "2023-05-05 19:59:44",
                "transferType":"in",
                "transferAmount":2277000,  
                "transactionContent": "chuyen tien mua iphone5",
                "referenceCode":"MBVCB.3278907685"          
            },
            {
                "requestId": "49684",
                "bankBrandName": "Vietcombank",
                "accountNumber": "0071000888888",
                "transactionDate": "2023-05-05 19:59:43",
                "transferType":"in",
                "transferAmount":2277000,  
                "transactionContent": "chuyen tien mua iphone4",
                "referenceCode":"MBVCB.3278907684"          
            },
            {
                "requestId": "49683",
                "bankBrandName": "Vietcombank",
                "accountNumber": "0071000888888",
                "transactionDate": "2023-05-05 19:59:42",
                "transferType":"in",
                "transferAmount":2277000,  
                "transactionContent": "chuyen tien mua iphone3",
                "referenceCode":"MBVCB.3278907683"          
            },
            {
                "requestId": "49682",
                "bankBrandName": "Vietcombank",
                "accountNumber": "0071000888888",
                "transactionDate": "2023-05-05 19:59:41",
                "transferType":"in",
                "transferAmount":2277000,  
                "transactionContent": "chuyen tien mua iphone2",
                "referenceCode":"MBVCB.3278907682"          
            },
            {
                "requestId": "49681",
                "bankBrandName": "Vietcombank",
                "accountNumber": "0071000888888",
                "transactionDate": "2023-05-05 19:59:40",
                "transferType":"in",
                "transferAmount":2277000,  
                "transactionContent": "chuyen tien mua iphone1",
                "referenceCode":"MBVCB.3278907681"          
            }
        ]
    }
  }
}


request gửi qua telemetry gửi yêu cầu cho BE (qua IoT)


response GW BE thành công
{
  "typeMessage": "control",
  "dataMessage": {
    "properties": {
      "command": "playSpeaker",
      "status": "success",
      "errorCode": null,
        "data": [
            {
                "requestId": "49685",
                "bankBrandName": "Vietcombank",
                "accountNumber": "0071000888888",
                "transactionDate": "2023-05-05 19:59:44",
                "transferType":"in",
                "transferAmount":2277000,  
                "transactionContent": "chuyen tien mua iphone5",
                "referenceCode":"MBVCB.3278907685"          
            },
            {
                "requestId": "49684",
                "bankBrandName": "Vietcombank",
                "accountNumber": "0071000888888",
                "transactionDate": "2023-05-05 19:59:43",
                "transferType":"in",
                "transferAmount":2277000,  
                "transactionContent": "chuyen tien mua iphone4",
                "referenceCode":"MBVCB.3278907684"          
            },
            {
                "requestId": "49683",
                "bankBrandName": "Vietcombank",
                "accountNumber": "0071000888888",
                "transactionDate": "2023-05-05 19:59:42",
                "transferType":"in",
                "transferAmount":2277000,  
                "transactionContent": "chuyen tien mua iphone3",
                "referenceCode":"MBVCB.3278907683"          
            },
            {
                "requestId": "49682",
                "bankBrandName": "Vietcombank",
                "accountNumber": "0071000888888",
                "transactionDate": "2023-05-05 19:59:41",
                "transferType":"in",
                "transferAmount":2277000,  
                "transactionContent": "chuyen tien mua iphone2",
                "referenceCode":"MBVCB.3278907682"          
            },
            {
                "requestId": "49681",
                "bankBrandName": "Vietcombank",
                "accountNumber": "0071000888888",
                "transactionDate": "2023-05-05 19:59:40",
                "transferType":"in",
                "transferAmount":2277000,  
                "transactionContent": "chuyen tien mua iphone1",
                "referenceCode":"MBVCB.3278907681"          
            }
        ]
    }
  }
}


# 5 bản tin OTA deivce BE -> Loa

{
  "typeMessage": "updateFirmware",
  "dataMessage": {
    "properties": {
      "command": "requestUpdatePaymentSpeaker",
      "data": {
        "Version": "1.0.1",
        "Statement": {
          "Effect": "Allow",
          "Action": "iot:UPDATE",
          "Resource": "https://stagingapionehome.vnpt-technology.vn/api/files/download?type=2&fileName=PaymentSpeaker1.0.1.tar.gz",
          "FileName": "PaymentSpeaker.1.0.1.tar.gz",
          "Size": "165355",
          "KeyValue": "",
          "Device": ""
        }
      }
    }
  }
}

reponse download ok

{
  "typeMessage": "updateFirmware",
  "downloadStatus":"success"  -> success/fail
  "error": null,
}
reponse update OTA ok
{
  "typeMessage": "updateFirmware",
  "otaStatus":"success"
  "error": null,
}
# 6 luồng xóa thiết bị từ BE-> Loa
{
  "typeMessage" : "commission",
  "dataMessage" : {
    "properties" : {
      "command" : "removePaymentSpeaker"
    }
  },
  "requestID" : "remove_paymentSpeaker******Internet"
}
reponse:
{
  "requestID" : "remove_paymentSpeaker******Internet",
  "status" : "success",
  "typeMessage" : "commission",
  "dataMessage" : {
    "properties" : {
      "command" : "removePaymentSpeaker",
      "data" : {
          "status" : "success"
        }
      }
    }
}
# 7 luồng báo % pin Loa ->BE
telemetry:
{
  "requestID": "",
  "typeMessage": "updateData"
  "dataMessage" : {
    "properties" : {
      "data": {
        "deviceEUI": "A4:C1:38:30:97:85",
        "battery":
        {
        "value": "1",
        "level":"low"
        },
        "volumer":
        {
          "value": "1"
        },
        "networkInfor":
        {
           "cellularBrand":"Vinaphone",
           "wifiName":null,
           "rssi"20
        }
      }
      }
    }
}

value: 0-100%
level: low: pin Yếu, high:bình thường

# 8 refesh token
=> check mẫu BE
