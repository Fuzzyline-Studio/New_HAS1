void TagCount(){
    tagCnt = 0;
    for(int  i = 0; i < 3; i++){
        if(tagState[i] == true)
            tagCnt++;
    }
    if(tagCnt == 1){
        Serial.println("Tag 1 detected");
        Mp3PlayLargeFolder(1, VE2);
    }
    else if(tagCnt == 2){
        Serial.println("Tag 2 detected");
        Mp3PlayLargeFolder(1, VE3);
    }
    else if(tagCnt >= 3){
        SetEscapeLight(false); // 로컬 탈출 즉시 소등, 서버 전송 실패와 무관
        Serial.println("Escape Activate");
        Mp3PlayLargeFolder(1, VE4);
        // 탈출을 발동시킨 3명 명단을 escape보다 먼저 보낸다. 예전에는 EscapeClose()와
        // delay(3000)이 끝난 뒤 GameTimerFunc의 FlushPendingTagSend()에서야 나가서
        // escape 후 7~15초 뒤에 도착했고, 서버는 게임이 끝난 뒤라 세 번째 탈출자를
        // 놓쳤다(1호점 2026-12-26 세션 2101). 오디오(VE4)는 이미 나갔으므로 여기서
        // HTTP 왕복 1회가 더 들어가도 체감 지연은 없다.
        FlushPendingTagSend();
        SendDeviceStateWithRetry("escape");
        EscapeClose();
        GameTimer.disable(gameTimerId);
        ptrCurrentMode = WaitFunc;
        delay(3000);
        Mp3PlayLargeFolder(1, VE5);
    }

    for(int  i = 0; i < 3; i++)
        tagState[i] = false;
}