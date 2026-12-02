# veyra-psn-relay

공식 Veyra로 **다른 네트워크에 있는 PS5**에 리모트 플레이로 붙게 해 주는 중계 도우미입니다. VPN이나 Tailscale 없이 PSN 홀펀칭으로 PS5와 직접 통로를 엽니다.

공식 Veyra는 LAN 연결만 지원합니다. 이 도우미는 같은 PC의 `127.0.0.1`에서 PS5처럼 응답하고, Veyra가 보내는 LAN 방식 통신을 PSN 방식으로 바꿔 PS5에 넘깁니다. 그래서 Veyra 본체는 손대지 않고 공식판 그대로 씁니다.

```
공식 Veyra ──(127.0.0.1: TCP 9295, UDP 9296·9297·9302)──▶ vpr serve ──(PSN 홀펀칭: RUDP·데이터 구멍)──▶ PS5
```

## 무엇을 하나

| 단계 | 하는 일 |
|---|---|
| 링크 | PSN 세션을 만들고 PS5와 ctrl 구멍을 뚫는다(chiaki-ng 홀펀칭) |
| 재등록 | 그 통로 위에서 PS5에 다시 등록해 이번 키(regist key·morning)를 받는다. PIN은 필요 없다 |
| Veyra 프로필 | 받은 키로 호스트 `127.0.0.1` 프로필을 Veyra 프로필 폴더에 새로 쓴다. 기존 LAN 프로필은 건드리지 않는다 |
| ctrl 중계 | TCP 9295로 들어온 세션 요청 HTTP와 ctrl 흐름을 RUDP에 실어 보낸다 |
| 데이터 중계 | UDP 9296(스트림)·9297(senkusha)을 데이터 구멍 하나로 합쳐 넘긴다. 감싸거나 큐에 담지 않고 받은 버퍼를 곧바로 보낸다 |
| 탐색 흉내 | UDP 9302로 온 탐색 요청에 PS5 형식으로 답한다 |

## 준비

- Windows 10/11 x64, 공식 Veyra 설치
- PS5 설정 → 시스템 → 절전 모드 → 절전 모드 중 사용할 기능: **인터넷 연결 유지**, **네트워크를 통해 PS5 켜기** 켜기
- PS5 설정 → 시스템 → 리모트 플레이 → **리모트 플레이 사용** 켜기
- 집 공유기의 UPnP를 켜 두면 홀펀칭 성공률이 올라갑니다

### 빌드

Visual Studio 2022 Build Tools(C++), CMake, Ninja, vcpkg가 필요합니다.

```bat
git clone --recursive https://github.com/srinn/veyra-psn-relay
cd veyra-psn-relay
vcpkg install openssl libevent pkgconf json-c miniupnpc --triplet x64-windows-static
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE=%VCPKG_ROOT%\scripts\buildsystems\vcpkg.cmake -DVCPKG_TARGET_TRIPLET=x64-windows-static
cmake --build build
ctest --test-dir build
```

`build\vpr.exe`가 나옵니다.

## 1. PSN 로그인(처음 한 번)

```bat
vpr login-url
```

출력된 주소를 브라우저로 열어 PSN에 로그인합니다. 로그인이 끝나면 빈 화면으로 넘어가는데, 그때 **주소창의 전체 주소**를 복사해 아래처럼 넘깁니다.

```bat
vpr exchange --redirect "https://remoteplay.dl.playstation.net/remoteplay/redirect?code=..."
```

`tokens_saved=...\veyra-psn-relay\tokens.dat`가 나오면 끝입니다. 이후에는 `vpr serve`가 토큰을 알아서 갱신합니다.

## 2. 중계 켜기

```bat
vpr serve
```

계정 ID와 콘솔은 PSN에서 알아서 받아 옵니다. 계정에 콘솔이 여럿이면 리모트 플레이가 켜진 첫 콘솔을 고릅니다. 다른 콘솔을 쓰려면 `--duid <16진수>`로 지정합니다.

정상이면 아래 순서로 찍힙니다. 같은 내용이 `logs\vpr.log`에도 남습니다.

```
link=open
regist=ok ...
profile=<32자>.dat
serve=ready ctrl=9295 stream=9296 senkusha=9297 discovery=9302
data=open
stream=running
```

끝낼 때는 창에서 Ctrl+C를 누릅니다.

## 3. Veyra 설정

1. `serve=ready`가 뜬 뒤 Veyra를 켭니다(이미 켜져 있으면 다시 켭니다).
2. 콘솔 목록에 호스트 **127.0.0.1**이 새로 보입니다. 그것을 골라 연결합니다.
3. 집에서 LAN으로 쓸 때는 원래 프로필(예: 192.168.0.78)을 그대로 고르면 됩니다.

`vpr serve`를 켤 때마다 키가 새로 발급되어 127.0.0.1 프로필이 새로 쓰입니다. 오래된 127.0.0.1 프로필은 Veyra에서 지워도 됩니다.

## 홀펀칭이 안 될 때

| 증상 | 확인할 것 |
|---|---|
| `error=token ...` · `link=failed stage=create` | 토큰이 만료됐거나 막혔습니다. `vpr login-url`부터 다시 로그인합니다 |
| `link=failed stage=upnp` | 이 PC 쪽 공유기에서 UPnP를 쓸 수 없습니다. 실패해도 홀펀칭은 시도되지만 성공률이 낮아집니다 |
| `link=failed stage=start` | PS5가 꺼져 있거나 절전 모드의 인터넷 연결 유지가 꺼져 있습니다 |
| `link=failed stage=punch` | 양쪽 NAT 중 하나가 대칭형일 수 있습니다(휴대폰 테더링·회사망에서 흔함). 집 공유기 UPnP를 켜거나 다른 네트워크에서 다시 시도합니다 |
| `error=regist timeout` | 통로는 열렸지만 PS5가 등록에 답하지 않았습니다. PS5의 리모트 플레이 사용 설정을 확인하고 다시 켭니다 |
| `error=port busy ...` | 그 포트를 다른 프로그램이 쓰고 있습니다. 다른 중계나 chiaki 계열 프로그램을 끕니다 |
| `serve=ready` 뒤에 `data=open`이 안 뜬다 | Veyra가 127.0.0.1 프로필로 붙지 않았습니다. Veyra를 다시 켜고 127.0.0.1 호스트를 골랐는지 확인합니다 |

홀펀칭은 중계 서버를 쓰지 않으므로 네트워크 조합에 따라 끝내 실패할 수 있습니다. 이 도구는 TURN 같은 중계 서버를 두지 않습니다.

## 토큰 주의

- `tokens.dat`는 Windows DPAPI로 암호화되어 **같은 PC의 같은 Windows 사용자**만 풀 수 있습니다. 다른 사람에게 주거나 다른 PC로 복사하지 마세요.
- 화면 출력과 `logs\vpr.log`에는 토큰 원문을 쓰지 않습니다(길이만 씁니다). 로그를 공유해도 토큰은 드러나지 않습니다.
- 토큰이 새었다고 생각되면 PSN 비밀번호를 바꾸고 `vpr login-url`부터 다시 로그인하세요.

## 현재 상태

부품별 단위 시험(ctest)은 모두 통과합니다. 다른 네트워크에서 공식 Veyra로 연결하는 실측은 진행 중입니다. 알려진 위험이 하나 있습니다. chiaki-ng는 PSN 경로에서 PS5의 ctrl 암호 카운터를 한 칸 더 올리는데, LAN 모드인 Veyra는 그렇게 하지 않습니다. 그래서 ctrl이 PS5에서 거부되면 중계가 ctrl을 다시 암호화해야 할 수 있습니다.

## 라이선스

chiaki-ng(AGPL-3.0)을 서브모듈로 사용합니다. 배포할 때는 chiaki-ng의 AGPL-3.0 조건을 따라야 합니다.
