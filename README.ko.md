# Monitor Sleep

[English](README.md) | 한국어

컴퓨터는 켜 둔 채 **모니터만 끄는** 작은 Windows 트레이 도구입니다.
단축키, 트레이 아이콘, 명령줄로 모니터를 끄거나, 컴퓨터를 잠글 때마다 꺼지게 할 수 있습니다. 마우스를 움직이거나 키를 누르면 다시 켜집니다.

- 네이티브 C로 만든 단일 실행 파일(약 69 KB), 별도 런타임 불필요
- 전역 단축키 두 개(`Hotkey`, 기본 `Win+Shift+Z`, 그리고 선택 사항인 `Hotkey2`), 트레이 메뉴, 명령줄 `--off`
- 컴퓨터가 잠길 때마다 모니터 끄기(`Win+L`을 비롯한 모든 잠금 방법), 기본으로 켜져 있음
- 모니터를 끄기 전에 컴퓨터를 잠그는 옵션
- 단축키에서 손을 뗀 뒤에 끄므로 모니터가 꺼진 상태로 유지됨
- 모니터가 꺼져 있을 때 단축키를 누르면 켜지고, 켜진 상태로 유지됨
- 다른 프로그램이 단축키를 쓰고 있으면, 단축키가 비는 대로 Monitor Sleep이 사용
- Windows 시작 시 자동 실행(작업 관리자의 시작 앱 설정을 따름)
- 밝은 작업 표시줄과 어두운 작업 표시줄에 맞춰 바뀌는 트레이 아이콘

## 설치

설치 프로그램은 없습니다. Monitor Sleep은 `monitor-sleep.exe`가 있는 위치에서 그대로 실행됩니다.

1. `monitor-sleep.exe`를 계속 둘 폴더에 넣습니다. 예: `%LOCALAPPDATA%\Programs\MonitorSleep\`
2. 그 위치에서 실행합니다.
3. Windows에 로그인할 때 실행되게 하려면 트레이 메뉴에서 "Run at startup"을 선택합니다.

"Run at startup"은 실행 중인 exe의 전체 경로를 등록합니다. 나중에 그 파일을 지우거나 옮기면 로그인할 때 Monitor Sleep이 실행되지 않으며, 오류도 표시되지 않습니다. 전용 폴더에서 실행하고 있다면 내려받은 zip이나 다운로드 폴더의 사본은 지워도 됩니다.

exe를 옮겼다면 새 위치에서 실행한 뒤 "Run at startup"을 다시 선택하세요. 이 항목은 등록된 경로가 실행 중인 exe와 같을 때만 체크되어 보입니다.

설정은 `%APPDATA%\MonitorSleep\monitor-sleep.ini`에 따로 저장되므로, exe를 옮기거나 교체해도 그대로 유지됩니다.

## 사용법

```
monitor-sleep.exe                                  트레이에서 실행, 전역 단축키 사용
monitor-sleep.exe --off [ms] [--lock|--no-lock]    모니터를 한 번 끄고 종료
```

`--off`는 바로가기나 작업 스케줄러에서 쓰기 위한 옵션입니다. 기본적으로 설정 파일의 값을 따르며, 해당 실행에 한해 바꿀 수 있습니다.
`ms`는 `DelayMs`(0-60000)를, `--lock` / `--no-lock`은 `LockOnSleep`을 대신합니다.

두 형식 모두 `--config <file>`을 붙이면 기본 설정 파일 대신 지정한 설정 파일을 사용합니다. 파일이 없으면 기본 설정으로 만들어집니다.

트레이 아이콘:

- 더블클릭: 모니터 끄기
- 오른쪽 클릭: 메뉴 열기

| 메뉴 항목 | 동작 |
|---|---|
| Turn off monitors | 모니터를 끕니다 |
| Also lock the computer | 체크하면 모니터를 끄기 전에 컴퓨터를 잠급니다 |
| Turn off monitors when locked | 체크하면 컴퓨터가 잠길 때마다 모니터를 끕니다 |
| Run at startup | Windows에 로그인할 때 Monitor Sleep을 실행합니다 |
| Edit settings... | 설정 파일을 메모장으로 엽니다 |
| Reload settings | 설정 파일을 다시 적용합니다 |
| Exit | Monitor Sleep을 종료합니다 |

트레이 인스턴스는 하나만 실행됩니다. 다시 실행하면 "Already running in the notification area." 알림이 표시됩니다.

## 설정

설정은 `%APPDATA%\MonitorSleep\monitor-sleep.ini`에 저장되며, 이 파일은 처음 실행할 때 만들어집니다.

```ini
; Monitor Sleep settings. After editing, choose "Reload settings" in the tray menu.
;
; Hotkey, Hotkey2  each turns the monitors off. Modifiers Ctrl, Alt, Shift, Win and one key,
;   joined with '+'. Keys: A-Z, 0-9, F1-F24, Pause, ScrollLock, Insert, Home, End, PageUp,
;   PageDown, Num0-Num9, Space, ...   Leave empty to disable.
;   Win+L cannot be a hotkey (Windows reserves it); use OffOnLock for that.
; DelayMs  wait in milliseconds before the monitors turn off (0-60000).
; LockOnSleep  1 = lock the computer before turning the monitors off, 0 = do not lock.
; OffOnLock  1 = turn the monitors off whenever the computer is locked (Win+L, etc.), 0 = do not.
[Settings]
Hotkey=Win+Shift+Z
Hotkey2=
DelayMs=500
LockOnSleep=0
OffOnLock=1
```

| 키 | 기본값 | 의미 |
|---|---|---|
| `Hotkey` | `Win+Shift+Z` | 모니터를 끄는 단축키. 보조 키와 키 하나를 `+`로 잇습니다. 비워 두면 사용하지 않습니다. |
| `Hotkey2` | 비어 있음 | 같은 동작을 하는 두 번째 단축키. 비워 두면 사용하지 않습니다. |
| `DelayMs` | `500` | 모니터를 끄기 전에 기다리는 시간(밀리초, 0-60000). |
| `LockOnSleep` | `0` | `1`이면 모니터를 끄기 전에 컴퓨터를 잠급니다. 메뉴의 "Also lock the computer"와 같습니다. |
| `OffOnLock` | `1` | `1`이면 컴퓨터가 잠길 때마다 모니터를 끕니다. 메뉴의 "Turn off monitors when locked"와 같습니다. |

파일을 고친 뒤에는 트레이 메뉴에서 "Reload settings"를 선택하세요. 파일에 없는 키는 기본값을 사용합니다.

단축키:

- 두 단축키는 같은 동작을 합니다. 모니터를 끄고, `LockOnSleep=1`이면 그 전에 컴퓨터를 잠급니다.
- `Hotkey2`가 `Hotkey`와 같으면 무시됩니다.
- 단축키를 다른 프로그램이 쓰고 있으면 알림으로 알려 줍니다. Monitor Sleep은 5초마다 다시 확인하고, 단축키가 비면 그때부터 사용합니다. 그 전까지는 트레이 메뉴를 쓰거나 설정 파일에서 단축키를 바꾸세요.
- `Win+L`은 Windows가 컴퓨터를 잠그는 데 쓰기 때문에 단축키로 쓸 수 없습니다. `Hotkey`나 `Hotkey2`에 지정하면 건너뜁니다. `Win+L`을 누를 때 모니터를 끄려면 "Turn off monitors when locked"를 켜세요.

잠길 때 모니터 끄기:

- `OffOnLock=1`이면 컴퓨터가 어떤 방법으로 잠기든 모니터를 끕니다. `Win+L`, Ctrl+Alt+Del > 잠금, 시작 메뉴, 자동 잠금이 모두 해당합니다.
- 이 기능은 Monitor Sleep이 트레이에서 실행 중일 때 동작합니다. `--off`는 이 설정을 사용하지 않습니다.

## 동작 방식

Monitor Sleep은 자체 message-only 창을 만들고, 그 창에 대한 `WM_SYSCOMMAND` / `SC_MONITORPOWER`를 `DefWindowProc`에 넘겨 모니터를 끕니다.
트레이 앱에서는 이 작업을 트레이 아이콘과 단축키를 처리하는 스레드와 분리된 작업 스레드에서 실행합니다.

모니터를 끌 때마다 다음 순서를 거칩니다.

1. 모든 키와 마우스 버튼에서 손을 뗄 때까지 기다립니다(최대 5초). 모니터가 꺼진 뒤에 키를 떼면 모니터가 다시 켜지기 때문입니다. 컴퓨터가 잠겨서 시작된 끄기(`OffOnLock`)에서는 이 단계를 건너뜁니다. 잠금 화면에서는 키 상태를 정확히 읽을 수 없기 때문입니다.
2. `DelayMs`만큼 기다립니다.
3. 잠금을 켜 둔 경우 컴퓨터를 잠그고, 잠금 화면이 표시될 때까지 기다린 뒤(최대 5초) 1초를 더 기다립니다. 잠금 화면이 나타나면서 모니터가 다시 켜질 수 있기 때문입니다. `OffOnLock`으로 시작된 경우에는 이미 잠긴 상태이므로 이 단계에서는 기다리기만 합니다.
4. 모니터를 끕니다.

그 밖의 동작:

- `GUID_CONSOLE_DISPLAY_STATE`로 디스플레이 상태를 추적합니다. 디스플레이가 꺼져 있을 때나 켜진 지 2초 이내에 누른 단축키로는 모니터를 끄지 않습니다.
- 잠금은 세션 알림(`WTSRegisterSessionNotification`, `WTS_SESSION_LOCK`)으로 감지합니다.
- 끄기가 진행 중일 때 들어온 요청은 무시합니다.
- 로그인 직후처럼 트레이 아이콘을 추가하지 못한 경우 2초마다 다시 시도합니다.

> 참고: 노트북처럼 Modern Standby(S0 저전력 유휴)를 쓰는 PC에서는 디스플레이가 꺼질 때 Windows가 시스템 전체를 대기 상태로 전환할 수 있습니다.
> `powercfg /a`로 사용할 수 있는 절전 상태를 확인하세요. S3만 지원하는 데스크톱에서는 모니터만 꺼집니다.

## 빌드

MinGW-w64(`gcc`, `windres`)가 PATH에 있어야 합니다.

```powershell
.\build.ps1        # dist\monitor-sleep.exe 와 도구들을 dist\ 에 빌드
```

빌드에는 Python이 필요하지 않습니다. 앱 아이콘을 바꾸려면 `python tools/make_icon.py`(Pillow 필요)로 `src/app.ico`를 다시 만든 뒤 빌드하세요.

## 테스트

```powershell
dist\selftest.exe "$PWD\dist\monitor-sleep.exe" 3   # 실제로 모니터를 끄고 켭니다
```

`selftest`를 실행하기 전에 Monitor Sleep을 종료하세요. Monitor Sleep이 이미 실행 중이면 테스트는 실패로 끝납니다.
`selftest`는 `--config`로 자체 설정 파일 `%TEMP%\monitor-sleep-selftest.ini`(단축키 `Ctrl+Shift+M`, `OffOnLock=0`)를 지정해 Monitor Sleep을 실행하므로, 사용자의 설정을 읽거나 바꾸지 않습니다.
`GUID_CONSOLE_DISPLAY_STATE`로 디스플레이 상태를 지켜보면서 다음을 확인합니다.

1. `--off 0`이 스스로 종료 코드 0으로 끝나고 모니터가 꺼지는지
2. 단축키를 300 ms 동안 눌렀을 때(`SendInput`으로 입력) 키를 뗀 뒤에야 모니터가 꺼지고, 꺼진 상태로 유지되는지
3. 마우스 입력으로 모니터가 다시 켜지고, 그 뒤 트레이 창이 1초 안에 메시지에 응답하는지
4. 모니터가 꺼져 있을 때 단축키를 누르면 켜지고, 켜진 상태로 유지되는지

2번과 3번은 지정한 횟수만큼 반복합니다(기본 3회).

테스트 중에는 키보드와 마우스를 건드리지 마세요. 실제 입력이 들어가면 모니터가 일찍 켜져 실패로 표시될 수 있습니다.
잠금 관련 옵션은 컴퓨터를 실제로 잠그기 때문에 테스트하지 않습니다.

진단 도구:

- `dist\probe.exe self-msgonly|self-hidden|bcast-send`: 선택한 전송 방식으로 모니터를 끄면서 디스플레이 상태와 끄기 호출에 걸린 시간을 기록합니다
- `dist\hungscan.exe`: 1초 안에 메시지에 응답하지 않는 최상위 창을 나열합니다

## 프로젝트 구조

```
src/main.c          트레이 앱
src/app.rc          버전 정보, 아이콘, 매니페스트 리소스
src/app.ico         앱 아이콘
src/app.manifest    DPI 인식, asInvoker
tools/selftest.c    종단 간 테스트
tools/probe.c       끄기 호출 시간 측정
tools/hungscan.c    응답 없는 창 검사
tools/make_icon.py  src/app.ico 생성
build.ps1           빌드 스크립트
```

## 라이선스

[MIT](LICENSE)
