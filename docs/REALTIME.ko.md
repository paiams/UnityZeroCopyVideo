# 실시간 스트리밍과 장시간 검증

## 운영할 때

- Windows x64에서 권장하는 조합은 D3D12, 호환되는 NVIDIA GPU, NV12 출력이다. `ZeroCopyActive`를 채널별로 확인한다. CUDA 디코딩 중에도 D3D11 및 RGBA는 CPU를 경유한다. 카메라가 60 FPS를 보내면 Unity의 실제 렌더 빈도에도 여유가 필요하다. 렌더 목표를 60과 120으로 나눠 비교하는 이유다.
- 외부 SDK에서 한 번에 한 개의 완전한 Annex-B 접근 단위를 `PushPacket`으로 보낸다. 입력을 무제한 보관하는 SDK 내부 큐도 확인한다. 푸시 성공은 동기식 디코드나 표시 완료를 보장하지 않는다. PTS는 마이크로초 단위이며 모르면 기본값을 사용한다.
- raw 및 라이브 URL을 열면 H.264 IDR 또는 HEVC BLA·IDR·CRA부터 디코딩한다. 그 전에 받은 종속 영상은 압축 입력 폐기로 집계한다. 같은 패킷에 영상보다 먼저 온 코덱 헤더는 보존한다. GOP 중간의 P 프레임을 처음부터 NVDEC에 넘겨 AUTO가 소프트웨어로 전환되는 문제를 피한다. IDR 없이 점진적으로 화면을 갱신하는 송출기는 이 시작 정책에 맞지 않을 수 있다.
- 압축 입력은 최대 60개다. 실시간 입력이 8개 이상 밀린 상태에서 H.264 IDR 또는 HEVC BLA·IDR·CRA를 받으면 이전 대기분을 건너뛴다. 새 접근 단위에 필요한 헤더가 모두 없을 때는 큐의 파라미터 세트를 보존한다. 용량 초과나 손상으로 참조를 잃으면 다음 복구 지점까지 종속 영상을 건너뛴다. 복구 지연은 송출기의 키프레임 간격에 좌우된다. 1초 이내 간격과 파라미터 세트 반복을 우선 시험한다.
- 디코드 완료 큐의 기본 용량은 3이다. 가장 먼저 준비된 장의 대기 시간이 25ms 이내이면 두 장까지 순서대로 표시한다. 세 장이 8ms 안에 함께 준비된 경우에도 같은 방식으로 처리한다. 모두 제출 가능한 동일한 해상도·색 정보의 영상이어야 한다. 긴 정체 뒤에는 준비된 최신 장으로 복귀한다. 한 장만 보관하려면 `MaxQueuedFrames = 1`로 설정할 수 있다. 이때 렌더 타이밍이 어긋나면 드롭이 늘 수 있다.
- D3D12 명령과 원본·대상은 스트림당 최대 두 벌을 사용하며 펜스 완료 뒤에 재사용한다. 파괴된 스트림의 해제 대기 슬롯이 32개 이상이면 새 핸들의 첫 제출을 보류한다. GPU가 장기간 정지하면 표시와 종료도 지연될 수 있다. 동일한 D3D12 장치에서 겹쳐 동작하는 CUDA 디코더는 FFmpeg 장치 컨텍스트 하나를 공유하고 마지막 사용자가 닫히면 해제한다.
- `ZeroCopyVideoPlayer`의 raw 입력은 렌더 제출이 기본 2초 이상 멈추면 원래 재질로 돌아가며 다음 제출 시 영상을 다시 표시한다. 저빈도 입력이나 일시 정지 중 마지막 장면을 유지하는 용도에는 `RawFrameTimeout`을 늘리거나 0으로 설정한다. `ZeroCopyVideoStream`을 직접 쓰는 쪽은 표시 정책을 별도로 구현한다.
- `OpenUrl`의 성공은 비동기 열기 요청 수락을 뜻한다. RTSP/TCP, RTP, UDP, RTMP의 읽기 실패·연결 종료 및 재생 중 3초간 새 영상이 준비되지 않는 경우 새 디먹서와 디코더로 재시도한다. 첫 영상 이전의 I/O 제한은 10초다. 대기는 250ms부터 최대 2초까지 늘어나며 닫기·교체로 취소할 수 있다. 전송기·DNS·OS의 대기 동작에도 영향을 받으므로 복구 시간의 상한으로 해석하지 않는다. 코덱 불일치, 명시적인 인증 실패 등은 중단한다. RTSP 등에서 유한 VOD를 끝까지 재생하고 멈춰야 한다면 명시적으로 닫는다.
- 실시간 입력에는 FFmpeg의 스트림 분석 시간 0.5초와 코덱 탐색 패킷 수 8개를 설정했다. 사용하지 않는 오디오 스트림의 탐색이 영상 시작을 지연시키는 일을 줄인다. 생소한 포맷이나 스트림 정보가 늦게 오는 장비는 별도 시험해야 한다. `--audio-tail`은 합성 영상이 먼저 끝나고 AAC 신호만 계속되는 경우를 검사한다.
- 라이브 URL의 DTS 또는 PTS가 전진할 때 수신 경과 시간과 영상 시간의 증가분을 비교한다. 0.1%의 시계 오차를 허용하고 누적 차이가 1.5초 이상인 상태가 0.5초간 계속되면 연결을 다시 연다. 시간 정보가 없거나 멈춰 있으면 이 판정에는 한계가 있다. 송신 시점부터 이미 지연된 영상은 감지할 수 없다. 의도적으로 느리게 송출하거나 시각 정보가 부정확한 장비는 재연결이 반복될 수 있다.
- 로컬 파일 및 HTTP 입력은 EOF에서 잔여 영상을 꺼내고 자동 재접속하지 않는다. 탐색 가능한 로컬 파일만 타임스탬프에 맞춰 읽는다. URL은 EOF 후에도 선택된 상태다. `CloseUrl`로 닫은 뒤 코덱을 지정한 스트림은 raw로 복귀할 수 있다.
- `IsOpen`은 핸들의 존재를 나타낸다. 세션 교체·재연결 시 통계가 초기화되고 전환 중 조회는 0을 반환할 수 있다. `FramesRendered`는 텍스처 제출 수다. `FramesDropped`는 디코딩 후 버린 장수, `PacketsDropped`는 압축 단계에서 버린 입력 수다. 두 값을 분리해 기록한다. `QueuedFrames`는 디코딩 후 대기량이다. 화면 출력 지연과 압축 단계 적체를 이 값 하나로 판단할 수 없다.

## 영상이 밀려도 계속 제출될 때

GPU가 밀리면 새 텍스처를 제출하는 중에도 1초 이상 오래된 영상이 나올 수 있다. 제출 횟수가 전진하면 `RawFrameTimeout`은 새로 시작한다. 짧은 지연이 중요한 시스템에서는 `player.MaxLiveFrameAgeMs = 250;`처럼 화면을 유지할 수 있는 최대 시간을 정한다. 250ms는 설정 예시다. 기본 0은 이전의 표시 정책을 유지한다. 저속 영상, 재정렬이 많은 영상이나 원래 버퍼링이 필요한 입력은 너무 짧게 설정하면 계속 숨겨질 수 있다.

- `LiveFrameAgeUs`는 마지막으로 제출한 영상의 원래 패킷이 네이티브 디코더에 들어온 시점부터 현재까지의 마이크로초다. 아직 제출하지 않았거나, 유한 파일·HTTP 입력이거나, 시각을 연결할 수 없을 때는 −1이다. 호출자가 제공한 PTS와 로컬 시계는 별개다. 한 접근 단위에 한 장을 넣는다. [FFmpeg의 패킷·프레임 연계](https://ffmpeg.org/doxygen/8.0/avcodec_8h.html)를 사용하므로 여러 입력으로 화면 하나를 만들거나 디코더가 연계 정보를 돌려주지 않으면 한계가 있다.
- 제한이 켜진 경우 디코딩 뒤 변환 전과 렌더 제출 직전에 시간 초과 영상을 버린다. 참조에 필요한 압축 영상은 계속 디코딩하고, 해당 폐기는 `FramesDropped`에 포함한다. 이미 제출한 영상은 다음 Unity 갱신에서 원래 재질로 돌리고 새 제출이 확인되면 다시 표시한다. `ZeroCopyVideoPlayer`의 설정 변경은 다음 `Update`부터 적용한다. 로컬 파일과 HTTP 파일은 제외한다. 송신 전 지연, 네트워크나 디먹서의 대기, GPU에 제출한 뒤 완료될 때까지의 시간, 모니터 지연에는 상한을 두지 못한다. Unity 갱신 자체가 멈추면 화면을 즉시 숨길 수 없다.
- 직접 연동에서는 `ZeroCopyVideoStream.SetLiveFrameAgeLimitMs` 또는 `uzcv_set_live_frame_age_limit_ms`로 채널별 제한을 지정하고, `LiveFrameAgeUs` 또는 `uzcv_get_live_frame_age_us`로 이전 화면을 숨길 시점을 결정한다. 음수 제한은 C API에서 거부한다. 닫기 전까지 같은 핸들에서 소스를 바꿔도 제한은 유지되고, 기존 영상 시각은 세션마다 초기화된다. 이 두 함수는 0.1.0-exp.4에서 추가됐다. C ABI 1의 기존 함수와 구조체 크기는 그대로다. 새 함수를 호출할 때는 같은 버전의 DLL과 C# 래퍼를 쓴다.
- `Test-WindowsPlayer.ps1`은 raw 패킷을 한 장 넣고 400ms 동안 렌더를 멈춰 250ms 제한을 넘긴다. 이전 화면이 숨겨졌는지, 뒤늦게 도착한 장을 제출했는지, 새 장의 표시가 복구되는지 D3D11과 D3D12 양쪽에서 확인한다. 영상 정지 2초 조건은 이 검사와 따로 시험한다.

## 재현 준비

[Windows 빌드 안내](WINDOWS.md)에 따라 새 폴더에 패키지를 만들고 `Test-WindowsPlayer.ps1`까지 실행한다. 명령은 Windows 소스 ZIP을 푼 위치 또는 저장소 루트에서 실행한다. 예시의 `$b`에는 기존 빌드 결과가 있다. 각 측정의 출력 디렉터리는 새 경로를 사용한다. 테스트용 FFmpeg 실행 파일은 배포 라이브러리와 별개이며 libx264·libx265, lavfi, drawbox 및 DirectShow 지원이 필요하다. 결과 집계와 재연결 시험은 Python 3 표준 라이브러리를 사용한다.

```powershell
$b = 'C:/uzcv/out'
$encoder = 'C:/tools/ffmpeg.exe'
$bench = "$b/tests/uzcv_benchmark/Release/uzcv_benchmark.exe"
$dll = "$b/verified/Runtime/Plugins/x86_64/UnityZeroCopyVideo.dll"
$player = "$b/player-test/Player/Probe.exe"
$relay = 'C:/tools/mediamtx.exe'

ctest --test-dir $b -C Release --output-on-failure
& "$b/probe/uzcv_smoke_test.exe" --require-gpu
./scripts/Test-Realtime.ps1 -BuildDir $b -OutDir "$b/d12-60" -FFmpeg $encoder -Seconds 900 -RenderFps 60
./scripts/Test-Realtime.ps1 -BuildDir $b -OutDir "$b/d12-120" -Seconds 900 -RenderFps 120
./scripts/Test-Realtime.ps1 -BuildDir $b -OutDir "$b/latest" -Seconds 180 -RenderFps 60 -QueueDepth 1
./scripts/Test-Realtime.ps1 -BuildDir $b -OutDir "$b/d11" -Api 11 -Seconds 90
./scripts/Test-Realtime.ps1 -BuildDir $b -OutDir "$b/restarts" -Seconds 3 -Restarts 50
./scripts/Test-Realtime.ps1 -BuildDir $b -OutDir "$b/stalls" -Seconds 10 -Restarts 2 -StallMs 500
./scripts/Test-Realtime.ps1 -BuildDir $b -OutDir "$b/bursts" -Seconds 10 -Restarts 2 -BurstFrames 90
python scripts/Measure-Realtime.py "$b/d12-60" "$b/d12-120" "$b/d11" "$b/restarts" "$b/stalls" "$b/bursts"
& $bench --h264 "$b/clock.h264" --streams 4 --restarts 100 > "$b/dxgi.csv"
```

`Test-Realtime.ps1`은 최초 실행 때 1920×1080, 60 FPS, H.264, B 프레임 없음, GOP 60의 합성 패턴 600장을 만든다. 같은 입력 파일과 테스트 코드를 사용해 DLL과 Unity 패키지만 교체하고 동일한 실행 순서와 부하로 비교한다. 일반 Unity 프로젝트에 시험 코드를 추가하지 않는다.

- 독립된 입력 스레드가 각기 다른 시작 위치에서 네 채널에 푸시한다. Unity가 그린 각 사각형의 중앙 띠에서 흰색·검은색 기준과 프레임 번호 10비트를 읽는다. 처음·약 1초마다·마지막·버스트 복구 중 읽으며, 모든 프레임을 캡처하지 않는다. 10초마다 마커가 순환하므로 프레임 증가·정지·역행도 따로 검사한다.
- `frames.csv`의 `age_ms`는 실제 푸시 직전부터 카메라 렌더 타깃의 픽셀을 읽기까지의 시간이다. `source_age_ms`는 해당 프레임의 예정 입력 시각 기준이다. `feed_late_ms`는 구간 내 최대 공급 지각 시간이다. GPU 읽기 비용이 포함되며 센서 노출, 네트워크 전송, 실제 디스플레이 지연은 포함되지 않는다.
- `first_ms`는 닫기부터 첫 제출 관측까지 걸린 시간이다. `Player.log`의 `first_pixels_ms`는 네 화면의 식별 가능한 첫 출력까지 걸린 시간이다. 재시작하는 구간은 마지막 제출을 기다리지 않고 자르므로 `cut` 시점에 아직 처리 중인 입력이 있을 수 있다. 마지막 구간만 200ms 뒤 `drain`으로 검사한다. 이 대기 시간은 지연 백분위에서 제외한다.
- `-StallMs`는 렌더링만 정지한다. `-BurstFrames`는 입력을 모았다가 한 번에 보낸다. 후자는 10초 구간의 중간에 키프레임이 오는 시험이다. `recovery_ms`는 버스트를 풀기 시작한 뒤 네 채널의 `source_age_ms`가 모두 50ms 미만이 된 첫 표본까지 걸린 시간이다. 공백 구간의 지연과 건너뛴 압축 입력은 별도 확인한다.
- `LIVE_COMPLETE`는 시험이 끝나고 검증 조건을 통과한 상태다. 무손실 여부는 단일 구간의 `every_input_submitted`와 원시 카운터로 판정한다. 일반 구간에서 패킷 손실·역행·첫 영상 부재·마지막 ID 불일치·장시간 정지는 오류다. `steady_drop_pct`는 첫 정규 표본 이후의 디코드 후 드롭 비율이다. 의도적으로 입력을 끊거나 버린 조건의 성능을 일반 재생과 섞지 않는다.
- `memory.csv`에 프로세스 전용 할당량과 작업 집합, 핸들·스레드 수를 기록한다. [Windows의 GPU 프로세스 카운터](https://learn.microsoft.com/en-us/troubleshoot/windows-client/performance/gpu-process-memory-counters-report-wrong-value)는 재시작 때 과대 집계될 수 있다. 장치 전체 사용량과 네이티브 벤치마크의 [DXGI CurrentUsage](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_4/nf-dxgi1_4-idxgiadapter3-queryvideomemoryinfo)를 구분한다. 네이티브 시험은 실제 GPU를 사용하며 Unity 렌더 인터페이스를 모사한다. 워밍업 완료 후 활성 시점과 닫은 직후를 각각 비교한다.

## 짧은 묶음과 4채널 RTSP 부하

아래 두 시험은 합성 영상을 사용한다. 첫 시험은 작은 H.264 접근 단위를 세 장씩 익명 파이프로 보낸다. 입력 시점을 렌더 주기 안에서 0~16ms씩 바꿔 고정된 위상에서만 드롭이 사라지는 경우를 구별한다. `after_first_sec`는 첫 1초를 제외한 디코드 후 폐기 수다. 파일과 네트워크에서 들어오는 영상의 지연은 별도로 측정해야 한다.

```powershell
python scripts/Test-Batches.py $bench --ffmpeg $encoder --batch 3 --rate 60 --render 120 --seconds 15 --streams 4
& $encoder -nostdin -v error -n -r 60 -f h264 -i "$b/clock.h264" -frames:v 600 -vf format=yuv420p -c:v libx264 -threads 1 -preset veryfast -tune zerolatency -b:v 8M -maxrate 8M -bufsize 16M -g 60 -keyint_min 60 -sc_threshold 0 -bf 0 -colorspace bt709 -f h264 "$b/clock-8.h264"
$run = 'C:/uzcv/rtsp-load'
./scripts/Test-Relay.ps1 -BuildDir $b -OutDir $run -Clip "$b/clock-8.h264" -FFmpeg $encoder -MediaMTX $relay -Outages 4 -Seconds 15
python scripts/Measure-Relay.py $run
```

두 번째 시험은 데모를 새 폴더에 풀고 전용 Unity D3D12 Player를 빌드한다. `Test-Realtime.ps1`이 만든 합성 마커 영상 또는 위의 8Mbps 변형만 `-Clip`으로 지정한다. 네 송출기가 이 파일을 각각 반복하며 127.0.0.1의 MediaMTX로 RTSP/TCP 송출한다. [FFmpeg 입력 속도](https://ffmpeg.org/ffmpeg.html#Main-options)와 지연 후 따라잡기 속도를 모두 1배로 지정한다. 이 옵션을 지원하는 시험용 FFmpeg를 사용한다.

기존 `clock.h264`를 그대로 넣으면 고비트레이트 부하를 재현할 수 있다. 이 PC에서는 약 25.8Mbps씩 네 채널을 열자 Unity 수신기가 없는 대조 시험에서도 송출기 하나가 정지했다. bit/s와 FPS를 별개로 기록한다. 높은 비트레이트를 요구하는 환경은 송출기와 네트워크의 지속 처리 능력을 먼저 확인한다.

- 네 채널을 한 번씩 열고, `-Seconds`마다 송출기 하나를 순서대로 5초간 종료한다. 복구 때 원래 재질로 돌아갔는지, 나머지 세 채널에 추가 초기화가 없었는지 확인한다. 마지막 복구 후에도 한 구간 더 재생한다.
- 시험 송출기의 RTP 패킷 크기를 1,400바이트로 제한한다. MediaMTX의 1,452바이트 한도를 넘어 재패킷화하는 경우를 피한다. `events.txt`, `sender-*.progress`, `relay-server.log`, `Player.log`를 함께 확인한다. 송출 동작이 멈춘 경우와 수신한 패킷이 디코드·제출되지 않는 경우를 구분한다.
- `outages.csv`의 `cleared_ms`는 송출 종료 요청부터 이전 표시 제거까지, `resumed_ms`는 재시작 요청부터 새 제출 확인까지다. 제어 프로세스가 로그를 약 50ms 간격으로 확인한다.
- `relay.csv`의 픽셀 번호와 카운터를 약 1초마다 읽는다. `steady`는 각 세션의 첫 표본과 마지막 표본의 차이 합계다. 첫 표본까지의 폐기는 따로 집계한다. 마지막 표본 이후는 제외한다. `phase_drift_ms_by_session`은 실제 경과 시간에서 마커가 진행한 시간을 뺀 값이다. 양수는 영상이 시계보다 느리게 진행한 경우다. 송출기와 수신기 양쪽의 영향을 받는다. 마커가 정확히 한 주기 밀렸거나 같은 패턴을 쓰는 채널이 뒤바뀐 경우에는 구분에 한계가 있다.

## 입력 장애와 실제 카메라

```powershell
python scripts/Test-Reconnect.py $dll --ffmpeg $encoder --protocol raw --cycles 5
python scripts/Test-Reconnect.py $dll --ffmpeg $encoder --protocol udp --audio-tail --cycles 2 --gap 1
python scripts/Test-Reconnect.py $dll --ffmpeg $encoder --protocol rtsp --mediamtx $relay --slow-video --cycles 3 --gap 1
foreach ($proto in 'udp','rtp','rtsp','rtmp') {
    python scripts/Test-Reconnect.py $dll --ffmpeg $encoder --protocol $proto --cycles 3 --gap 5 --mediamtx $relay
    python scripts/Test-Reconnect.py $dll --ffmpeg $encoder --protocol $proto --cycles 3 --gap 5 --mediamtx $relay --player $player
}
```

raw 시험은 1080p의 긴 GOP를 밀어 넣고 분리된 헤더와 새 크기의 영상을 전달한다. 네트워크 시험은 합성 송출만 127.0.0.1에서 실행한다. RTSP·RTMP는 [MediaMTX v1.22.1](https://github.com/bluenviron/mediamtx/releases/tag/v1.22.1)을 별도 준비한다. 기본 시험은 소프트웨어 디코딩과 동일 핸들의 크기 변경, 취소를 검사한다. `--player`는 D3D12에서 네 번째 채널의 재연결, 새 색상·크기, CUDA 제로카피와 다른 세 개의 샘플 채널 연속성을 확인한다. 이 시험으로 공용망이나 실카메라 네 대의 장애 복구를 보장할 수 없다.

아래 명령만 실카메라를 켠다. 사용 권한을 확인한 뒤 장치 이름을 지정한다. 해당 장치가 DirectShow에서 H.264 1920×1080 30 FPS를 직접 출력해야 한다.

```powershell
python scripts/Test-Camera.py $bench --ffmpeg $encoder --device 'Web Camera' --seconds 30 --streams 1
```

영상은 재인코딩 없이 익명 파이프로 전달한다. 파일 기록·화면 표시·네트워크 송출 없이 GPU 텍스처 제출까지 계측한다. `--streams 4`는 한 카메라의 데이터를 네 디코더에 복제한다. `arrival_under_2ms`는 파서가 2ms 미만 간격으로 넘긴 접근 단위 수다. `all_packets_submitted`는 이 한 장당 한 입력인 조건의 무손실 판정이다. 실제 센서의 노출 시각과 종단 지연은 별도 계측해야 한다.
