import Foundation

extension AppLanguage {
    // Newline-delimited UTF-8 localization tables (one key list and one value block per language).
    static let strings: [String: [String: String]] = {
        let keys = rawKeys.split(separator: "\n", omittingEmptySubsequences: false).map(String.init)
        var result: [String: [String: String]] = [:]
        result.reserveCapacity(rawTables.count)
        for (code, block) in rawTables {
            let values = block.split(separator: "\n", omittingEmptySubsequences: false)
            var table: [String: String] = [:]
            table.reserveCapacity(keys.count + (code == "en" ? englishOnlyStrings.count : 0))
            for (key, value) in zip(keys, values) {
                table[key] = String(value)
            }
            if code == "en" {
                for (key, value) in englishOnlyStrings {
                    table[key] = value
                }
            }
            result[code] = table
        }
        return result
    }()

    // English-only technical/backend errors (AppLanguage.t falls back to "en" automatically).
    private static let englishOnlyStrings: [String: String] = [
        "direct.noInterface": "No active network connection",
        "devices.errorTitle": "Could not load devices",
        "update.checkFailedTitle": "Update check failed",
        "alert.openFailed": "Could not open {name}",
        "alert.checkTailscale": "Check that both devices are connected to Tailscale.",
        "alert.launchAtLoginFailed": "Could not update Launch at Login",
        "alert.remoteUnlockFailed": "Could not update Remote Unlock",
        "alert.launchAtLoginSummary": "macOS could not update the login item for TailRemote.",
        "alert.remoteUnlockSummary": "macOS could not update the Remote Unlock background service.",
        "alert.loginItemRequiresApproval": "Enable TailRemote under Allow in the Background (or Background App Activity) in System Settings → General → Login Items & Extensions, then try again.",
        "ai.directFailed": "Direct network couldn’t start on this port.",
        "ai.tailscaleFailed": "Tailscale connection hit an unexpected issue.",
        "tailscale.tunRequired": "Tailscale requires TUN mode (userspace unsupported).",
        "ai.updateFailed": "Couldn’t complete the update.",
    ]

    private static let rawKeys = """
    menu.local
    menu.connected
    menu.looking
    menu.noPeers
    menu.controlling
    menu.unavailable
    menu.open
    menu.connectTailscale
    menu.checkUpdates
    menu.updateAvailable
    menu.quit
    status.connected
    status.ready
    status.setupNeeded
    status.offline
    perm.title
    perm.screenName
    perm.screenDesc
    perm.accessibilityName
    perm.accessibilityDesc
    perm.grant
    perm.granted
    share.title
    share.scanOrCopy
    share.connecting
    share.copied
    share.copyLink
    tailscale.httpsRequired
    tailscale.openConsole
    direct.title
    direct.active
    direct.inactive
    direct.rotateHelp
    direct.portTooltip
    direct.portTitle
    direct.portApply
    direct.portHint
    direct.portInvalid
    devices.title
    devices.looking
    devices.emptyTitle
    devices.emptySub
    devices.controlling
    devices.online
    devices.offline
    devices.connect
    devices.connected
    devices.show
    footer.remoteUnlock
    footer.remoteUnlockHelp
    footer.launchAtLogin
    update.downloading
    update.verifying
    update.installing
    update.upToDateTitle
    update.upToDateBody
    update.ok
    update.availableTitle
    update.now
    update.later
    ai.copy
    ai.copied
    devices.wake
    devices.wakeSentVia
    devices.wakeNoRelay
    devices.wakeFailed
    time.justNow
    time.minAgo
    time.hourAgo
    time.dayAgo
    """

    private static let rawTables: [(String, String)] = [
        ("en", """
        TailRemote · Local
        TailRemote · {count} connected
        Looking for desktops…
        No other TailRemote desktops online
        {name} · Controlling this Mac
        {name} · Unavailable
        Open TailRemote…
        Connect to Tailscale
        Check for Updates…
        Update Available (v{version})…
        Quit TailRemote
        {count} connected
        Ready
        Setup needed
        Offline
        macOS permissions needed
        Screen Recording
        View this Mac’s screen
        Accessibility
        Control mouse and keyboard
        Grant
        Granted
        Share This Mac
        Scan with your phone, or copy the link
        Connecting to Tailscale…
        Copied
        Copy Link
        Enable HTTPS Certificates in Tailscale Admin
        Open Console
        Direct Network
        All interfaces active · choose an address to share
        Also allow Wi-Fi, EasyTier, NetBird, or WireGuard
        Reset access token and sign out existing browsers
        Click to change port
        Direct Network Port
        Apply
        1024-65535 (excluding 7443 and 17581)
        Enter a port between 1024 and 65535 (not 7443 or 17581).
        My Devices
        Looking for your other devices…
        No other devices yet
        Open TailRemote on another computer to connect in one click, or scan the QR code above from your phone.
        Controlling this Mac
        Online
        Offline
        Connect
        Connected
        Show
        Remote unlock
        Allow typing your password remotely on the macOS Lock Screen
        Launch at login
        Downloading v{version}… {pct}%
        Verifying update…
        Installing & restarting…
        You’re up to date
        TailRemote {version} is currently the newest version available.
        OK
        Update Available (v{version})
        Update Now
        Later
        Copy for AI
        Copied · Paste to AI
        Wake
        Wake packet sent via {host}
        No LAN relay
        Wake failed
        just now
        {n}m ago
        {n}h ago
        {n}d ago
        """),
        ("zh-Hans", """
        TailRemote · 仅本地
        TailRemote · {count} 个连接
        正在查找设备…
        暂无其他在线的 TailRemote 设备
        {name} · 正在控制此 Mac
        {name} · 不可用
        打开 TailRemote…
        连接 Tailscale
        检查更新…
        发现新版本 (v{version})…
        退出 TailRemote
        {count} 个连接
        就绪
        待授权
        离线
        需要 macOS 权限
        屏幕录制
        查看此 Mac 的屏幕画面
        辅助功能
        远程控制鼠标与键盘
        去授权
        已授权
        共享此 Mac
        用手机扫码，或复制链接
        正在连接 Tailscale…
        已复制
        复制链接
        请在 Tailscale 控制台开启 HTTPS 证书
        打开控制台
        直连网络
        所有网络已就绪 · 选择要共享的地址
        同时支持 Wi-Fi、EasyTier、NetBird 或 WireGuard
        重置访问口令并断开已连接的浏览器
        点击修改端口
        直连网络端口
        应用
        1024-65535（不含 7443 与 17581）
        请输入 1024 至 65535 之间的端口（不能为 7443 或 17581）。
        我的设备
        正在查找其他设备…
        暂无其他设备
        在另一台电脑打开 TailRemote 即可一键连接，或用手机扫描上方二维码。
        正在控制此 Mac
        在线
        离线
        连接
        已连接
        切换
        远程解锁
        允许在 macOS 锁屏界面远程输入密码
        开机自启
        正在下载 v{version}… {pct}%
        正在校验安装包…
        正在安装并重启…
        已是最新版本
        TailRemote {version} 已是当前最新版本。
        好
        发现新版本 (v{version})
        立即更新
        稍后
        复制给 AI 排错
        已复制 · 粘贴给 AI
        唤醒
        已通过 {host} 发送唤醒包
        无局域网中继
        唤醒失败
        刚刚
        {n} 分钟前
        {n} 小时前
        {n} 天前
        """),
        ("zh-Hant", """
        TailRemote · 僅本機
        TailRemote · {count} 個已連線
        正在搜尋裝置…
        目前無其他線上 TailRemote 裝置
        {name} · 正在控制此 Mac
        {name} · 無法使用
        開啟 TailRemote…
        連線至 Tailscale
        檢查更新…
        有新版本可用 (v{version})…
        結束 TailRemote
        {count} 個已連線
        就緒
        待授權
        離線
        需要 macOS 權限
        螢幕錄製
        檢視此 Mac 的螢幕畫面
        輔助使用
        遠端控制滑鼠與鍵盤
        前往授權
        已授權
        分享此 Mac
        用手機掃描 QR 碼，或複製連結
        正在連線至 Tailscale…
        已複製
        複製連結
        請在 Tailscale 管理主控台開啟 HTTPS 憑證
        開啟主控台
        直連網路
        所有介面已啟用 · 選擇要分享的位址
        同時支援 Wi-Fi、EasyTier、NetBird 或 WireGuard
        重設存取權杖並登出現有瀏覽器
        點擊變更連接埠
        直連網路連接埠
        套用
        1024-65535（不含 7443 與 17581）
        請輸入 1024 至 65535 之間的連接埠（不可為 7443 或 17581）。
        我的裝置
        正在搜尋其他裝置…
        尚無其他裝置
        在另一台電腦開啟 TailRemote 即可一鍵連線，或用手機掃描上方 QR 碼。
        正在控制此 Mac
        線上
        離線
        連線
        已連線
        切換
        遠端解鎖
        允許在 macOS 鎖定畫面遠端輸入密碼
        登入時啟動
        正在下載 v{version}… {pct}%
        正在驗證更新…
        正在安裝並重新啟動…
        已是最新版本
        TailRemote {version} 已是目前最新版本。
        好
        有新版本可用 (v{version})
        立即更新
        稍後
        複製給 AI 診斷
        已複製 · 貼給 AI
        喚醒
        已透過 {host} 傳送喚醒封包
        無同區網中繼
        喚醒失敗
        剛剛
        {n} 分鐘前
        {n} 小時前
        {n} 天前
        """),
        ("ja", """
        TailRemote · ローカル
        TailRemote · {count} 件接続中
        デバイスを検索中…
        他にオンラインの TailRemote デバイスはありません
        {name} · この Mac を操作中
        {name} · 利用不可
        TailRemote を開く…
        Tailscale に接続
        アップデートを確認…
        アップデートあり (v{version})…
        TailRemote を終了
        {count} 件接続中
        準備完了
        設定が必要
        オフライン
        macOS の権限が必要です
        画面収録
        この Mac の画面を表示
        アクセシビリティ
        マウスとキーボードを操作
        許可
        許可済み
        この Mac を共有
        スマホでスキャンするか、リンクをコピー
        Tailscale に接続中…
        コピー済み
        リンクをコピー
        Tailscale 管理画面で HTTPS 証明書を有効にしてください
        管理画面を開く
        ダイレクト接続
        全インターフェース有効 · 共有するアドレスを選択
        Wi-Fi、EasyTier、NetBird、WireGuard にも対応
        アクセストークンをリセットし、接続中のブラウザを切断
        クリックしてポートを変更
        ダイレクト接続ポート
        適用
        1024-65535（7443 と 17581 を除く）
        1024〜65535 のポートを入力してください（7443・17581 は不可）。
        マイデバイス
        他のデバイスを検索中…
        他のデバイスはありません
        別のコンピューターで TailRemote を開いてワンクリックで接続するか、スマホで上の QR コードを読み取ってください。
        この Mac を操作中
        オンライン
        オフライン
        接続
        接続済み
        表示
        リモートロック解除
        macOS のロック画面でリモートからのパスワード入力を許可
        ログイン時に起動
        v{version} をダウンロード中… {pct}%
        アップデートを検証中…
        インストールして再起動中…
        最新バージョンです
        TailRemote {version} は現在最新です。
        OK
        アップデートあり (v{version})
        今すぐアップデート
        後で
        AI 診断用にコピー
        コピー済み · AI に貼り付け
        スリープ解除
        {host} 経由で起動パケットを送信しました
        LAN 中継なし
        スリープ解除に失敗
        たった今
        {n}分前
        {n}時間前
        {n}日前
        """),
        ("ko", """
        TailRemote · 로컬
        TailRemote · {count}개 연결됨
        기기 검색 중…
        온라인 상태인 다른 TailRemote 기기가 없습니다
        {name} · 이 Mac 제어 중
        {name} · 사용 불가
        TailRemote 열기…
        Tailscale 연결
        업데이트 확인…
        업데이트 가능 (v{version})…
        TailRemote 종료
        {count}개 연결됨
        준비됨
        설정 필요
        오프라인
        macOS 권한 필요
        화면 기록
        이 Mac 화면 보기
        손쉬운 사용
        마우스 및 키보드 제어
        허용
        허용됨
        이 Mac 공유
        휴대폰으로 스캔하거나 링크 복사
        Tailscale에 연결 중…
        복사됨
        링크 복사
        Tailscale 관리 콘솔에서 HTTPS 인증서를 활성화하세요
        콘솔 열기
        직접 연결
        모든 네트워크 활성 · 공유할 주소 선택
        Wi-Fi, EasyTier, NetBird, WireGuard 연결도 허용
        액세스 토큰 재설정 및 기존 브라우저 로그아웃
        클릭하여 포트 변경
        직접 연결 포트
        적용
        1024-65535 (7443, 17581 제외)
        1024~65535 사이의 포트를 입력하세요 (7443, 17581 제외).
        내 기기
        다른 기기 검색 중…
        다른 기기가 아직 없습니다
        다른 컴퓨터에서 TailRemote를 열어 원클릭으로 연결하거나 위 QR 코드를 스캔하세요.
        이 Mac 제어 중
        온라인
        오프라인
        연결
        연결됨
        전환
        원격 잠금 해제
        macOS 잠금 화면에서 원격으로 암호 입력 허용
        로그인 시 실행
        v{version} 다운로드 중… {pct}%
        업데이트 검증 중…
        설치 및 재시작 중…
        최신 버전입니다
        현재 최신 버전(TailRemote {version})을 사용 중입니다.
        확인
        업데이트 가능 (v{version})
        지금 업데이트
        나중에
        AI용으로 복사
        복사됨 · AI에 붙여넣기
        깨우기
        {host} 경유로 깨우기 패킷을 보냈습니다.
        동일 LAN 릴레이 없음
        깨우기 실패
        방금 전
        {n}분 전
        {n}시간 전
        {n}일 전
        """),
        ("de", """
        TailRemote · Lokal
        TailRemote · {count} verbunden
        Suche nach Desktops…
        Keine weiteren TailRemote-Geräte online
        {name} · Steuert diesen Mac
        {name} · Nicht verfügbar
        TailRemote öffnen…
        Mit Tailscale verbinden
        Nach Updates suchen…
        Update verfügbar (v{version})…
        TailRemote beenden
        {count} verbunden
        Bereit
        Einrichtung nötig
        Offline
        macOS-Berechtigungen erforderlich
        Bildschirmaufnahme
        Bildschirm anzeigen
        Bedienungshilfen
        Maus & Tastatur steuern
        Erlauben
        Erlaubt
        Diesen Mac teilen
        Mit dem Handy scannen oder Link kopieren
        Verbindung zu Tailscale…
        Kopiert
        Link kopieren
        HTTPS-Zertifikate in der Tailscale-Konsole aktivieren
        Konsole öffnen
        Direktnetzwerk
        Alle Schnittstellen aktiv · Adresse zum Teilen wählen
        Auch WLAN, EasyTier, NetBird oder WireGuard zulassen
        Zugriffstoken zurücksetzen und aktive Browser abmelden
        Zum Ändern des Ports klicken
        Direktnetzwerk-Port
        Übernehmen
        1024-65535 (ohne 7443 und 17581)
        Gib einen Port zwischen 1024 und 65535 ein (nicht 7443 oder 17581).
        Meine Geräte
        Suche nach anderen Geräten…
        Noch keine anderen Geräte
        Öffne TailRemote auf einem anderen Computer oder scanne oben den QR-Code.
        Steuert diesen Mac
        Online
        Offline
        Verbinden
        Verbunden
        Anzeigen
        Fernentsperrung
        Passworteingabe auf dem macOS-Sperrbildschirm erlauben
        Bei Anmeldung öffnen
        v{version} wird geladen… {pct}%
        Update wird überprüft…
        Wird installiert & neu gestartet…
        Auf dem neuesten Stand
        TailRemote {version} ist die neueste Version.
        OK
        Update verfügbar (v{version})
        Jetzt aktualisieren
        Später
        Für KI kopieren
        Kopiert · In KI einfügen
        Aufwecken
        Wecksignal über {host} gesendet
        Kein LAN-Relay
        Aufwecken fehlgeschlagen
        gerade eben
        vor {n} Min.
        vor {n} Std.
        vor {n} T.
        """),
        ("fr", """
        TailRemote · Local
        TailRemote · {count} connecté(s)
        Recherche d’appareils…
        Aucun autre appareil TailRemote en ligne
        {name} · Contrôle ce Mac
        {name} · Indisponible
        Ouvrir TailRemote…
        Se connecter à Tailscale
        Rechercher des mises à jour…
        Mise à jour disponible (v{version})…
        Quitter TailRemote
        {count} connecté(s)
        Prêt
        À configurer
        Hors ligne
        Autorisations macOS requises
        Enregistrement de l’écran
        Afficher l’écran de ce Mac
        Accessibilité
        Contrôler souris et clavier
        Autoriser
        Autorisé
        Partager ce Mac
        Scannez avec votre téléphone ou copiez le lien
        Connexion à Tailscale…
        Copié
        Copier le lien
        Activez les certificats HTTPS dans la console Tailscale
        Ouvrir la console
        Réseau direct
        Toutes les interfaces actives · choisissez une adresse
        Autoriser aussi Wi-Fi, EasyTier, NetBird ou WireGuard
        Réinitialiser le jeton et déconnecter les navigateurs
        Cliquer pour modifier le port
        Port du réseau direct
        Appliquer
        1024-65535 (hors 7443 et 17581)
        Saisissez un port entre 1024 et 65535 (hors 7443 et 17581).
        Mes appareils
        Recherche d’autres appareils…
        Aucun autre appareil
        Ouvrez TailRemote sur un autre ordinateur ou scannez le QR code ci-dessus.
        Contrôle ce Mac
        En ligne
        Hors ligne
        Se connecter
        Connecté
        Afficher
        Déverrouillage à distance
        Autoriser la saisie du mot de passe à distance sur l’écran verrouillé
        Ouvrir avec la session
        Téléchargement de v{version}… {pct}\u{00A0}%
        Vérification…
        Installation et redémarrage…
        À jour
        TailRemote {version} est la dernière version disponible.
        OK
        Mise à jour disponible (v{version})
        Mettre à jour
        Plus tard
        Copier pour l’IA
        Copié · Coller dans l’IA
        Réveiller
        Signal de réveil envoyé via {host}
        Aucun relais LAN
        Échec du réveil
        à l’instant
        il y a {n} min
        il y a {n} h
        il y a {n} j
        """),
        ("es", """
        TailRemote · Local
        TailRemote · {count} conectado(s)
        Buscando equipos…
        No hay otros equipos TailRemote en línea
        {name} · Controlando este Mac
        {name} · No disponible
        Abrir TailRemote…
        Conectar a Tailscale
        Buscar actualizaciones…
        Actualización disponible (v{version})…
        Salir de TailRemote
        {count} conectado(s)
        Listo
        Sin configurar
        Sin conexión
        Se requieren permisos de macOS
        Grabación de pantalla
        Ver la pantalla de este Mac
        Accesibilidad
        Controlar ratón y teclado
        Permitir
        Permitido
        Compartir este Mac
        Escanea con tu teléfono o copia el enlace
        Conectando a Tailscale…
        Copiado
        Copiar enlace
        Activa los certificados HTTPS en la consola de Tailscale
        Abrir consola
        Red directa
        Todas las interfaces activas · elige una dirección
        Permitir también Wi-Fi, EasyTier, NetBird o WireGuard
        Restablecer token y cerrar sesiones activas
        Haz clic para cambiar el puerto
        Puerto de red directa
        Aplicar
        1024-65535 (excepto 7443 y 17581)
        Introduce un puerto entre 1024 y 65535 (excepto 7443 y 17581).
        Mis dispositivos
        Buscando otros dispositivos…
        Aún no hay otros dispositivos
        Abre TailRemote en otro equipo o escanea el código QR de arriba con tu teléfono.
        Controlando este Mac
        En línea
        Sin conexión
        Conectar
        Conectado
        Mostrar
        Desbloqueo remoto
        Permitir escribir la contraseña a distancia en la pantalla de bloqueo de macOS
        Abrir al iniciar sesión
        Descargando v{version}… {pct}%
        Verificando actualización…
        Instalando y reiniciando…
        Estás al día
        TailRemote {version} es la versión más reciente.
        Aceptar
        Actualización disponible (v{version})
        Actualizar ahora
        Más tarde
        Copiar para IA
        Copiado · Pegar en IA
        Despertar
        Paquete de activación enviado vía {host}
        Sin relay LAN
        Error al despertar
        ahora mismo
        hace {n} min
        hace {n} h
        hace {n} d
        """),
        ("pt", """
        TailRemote · Local
        TailRemote · {count} conectado(s)
        Procurando computadores…
        Nenhum outro computador TailRemote online
        {name} · Controlando este Mac
        {name} · Indisponível
        Abrir TailRemote…
        Conectar ao Tailscale
        Verificar atualizações…
        Atualização disponível (v{version})…
        Encerrar TailRemote
        {count} conectado(s)
        Pronto
        Configurar
        Offline
        Permissões do macOS necessárias
        Gravação de Tela
        Ver a tela deste Mac
        Acessibilidade
        Controlar mouse e teclado
        Permitir
        Permitido
        Compartilhar este Mac
        Escaneie com seu celular ou copie o link
        Conectando ao Tailscale…
        Copiado
        Copiar link
        Ative os certificados HTTPS no console do Tailscale
        Abrir console
        Rede direta
        Todas as interfaces ativas · escolha um endereço
        Permitir também Wi-Fi, EasyTier, NetBird ou WireGuard
        Redefinir token de acesso e desconectar navegadores
        Clique para alterar a porta
        Porta de rede direta
        Aplicar
        1024-65535 (exceto 7443 e 17581)
        Digite uma porta entre 1024 e 65535 (exceto 7443 e 17581).
        Meus dispositivos
        Procurando outros dispositivos…
        Ainda não há outros dispositivos
        Abra o TailRemote em outro computador para conectar com um clique, ou escaneie o código QR acima.
        Controlando este Mac
        Online
        Offline
        Conectar
        Conectado
        Mostrar
        Desbloqueio remoto
        Permitir digitar sua senha na tela bloqueada do macOS
        Abrir ao iniciar sessão
        Baixando v{version}… {pct}%
        Verificando atualização…
        Instalando e reiniciando…
        Tudo atualizado
        TailRemote {version} já é a versão mais recente.
        OK
        Atualização disponível (v{version})
        Atualizar agora
        Mais tarde
        Copiar para IA
        Copiado · Cole na IA
        Acordar
        Pacote de ativação enviado via {host}
        Sem relay LAN
        Falha ao acordar
        agora
        há {n} min
        há {n} h
        há {n} d
        """),
    ]
}
