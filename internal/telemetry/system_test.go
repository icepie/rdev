package telemetry

import "testing"

func TestDetectLinuxDistroFromProbe(t *testing.T) {
	debianBase := "PRETTY_NAME=\"Debian GNU/Linux 12 (bookworm)\"\nID=debian\n"

	cases := []struct {
		name     string
		probe    linuxDistroProbe
		wantName string
		wantID   string
	}{
		{
			name: "fnOS via /etc/issue and /usr/trim",
			probe: linuxDistroProbe{
				kernel:     "6.6.38-trim",
				osRelease:  debianBase,
				issue:      "OS version: fnOS v0.8.45\n",
				hasTrimDir: true,
			},
			wantName: "fnOS v0.8.45",
			wantID:   "fnos",
		},
		{
			name: "fnOS via /usr/trim without version",
			probe: linuxDistroProbe{
				osRelease:  debianBase,
				hasTrimDir: true,
			},
			wantName: "fnOS",
			wantID:   "fnos",
		},
		{
			name: "Synology DSM",
			probe: linuxDistroProbe{
				synologyVer: "majorversion=\"7\"\nproductversion=\"7.2.1\"\nbuildnumber=\"69057\"\n",
			},
			wantName: "Synology DSM 7.2.1",
			wantID:   "synology",
		},
		{
			name: "Unraid",
			probe: linuxDistroProbe{
				osRelease: "NAME=Slackware\nID=slackware\n",
				unraidVer: "version=\"6.12.10\"\n",
			},
			wantName: "Unraid 6.12.10",
			wantID:   "unraid",
		},
		{
			name: "Proxmox VE over Debian",
			probe: linuxDistroProbe{
				kernel:    "6.8.12-4-pve",
				osRelease: debianBase,
				hasPVE:    true,
			},
			wantName: "Proxmox VE",
			wantID:   "proxmox",
		},
		{
			name: "TrueNAS SCALE",
			probe: linuxDistroProbe{
				osRelease:  debianBase,
				etcVersion: "TrueNAS-SCALE-24.04.2\n",
			},
			wantName: "TrueNAS-SCALE-24.04.2",
			wantID:   "truenas",
		},
		{
			name: "QNAP QTS",
			probe: linuxDistroProbe{
				qnapConf: "[System]\nModel = TS-464\nVersion = 5.1.8\nQTS = 1\n",
			},
			wantName: "QNAP QTS 5.1.8",
			wantID:   "qnap",
		},
		{
			name: "Armbian over Debian",
			probe: linuxDistroProbe{
				osRelease:      debianBase,
				armbianRelease: "BOARD=orangepi5\nVERSION=24.8.1\n",
			},
			wantName: "Armbian 24.8.1",
			wantID:   "armbian",
		},
		{
			name: "OpenWrt",
			probe: linuxDistroProbe{
				openwrtRelease: "DISTRIB_ID='OpenWrt'\nDISTRIB_DESCRIPTION='OpenWrt 23.05.5'\n",
			},
			wantName: "OpenWrt 23.05.5",
			wantID:   "openwrt",
		},
		{
			name: "Ubuntu standard os-release",
			probe: linuxDistroProbe{
				osRelease: "PRETTY_NAME=\"Ubuntu 24.04.1 LTS\"\nNAME=\"Ubuntu\"\nID=ubuntu\nID_LIKE=debian\n",
			},
			wantName: "Ubuntu 24.04.1 LTS",
			wantID:   "ubuntu",
		},
		{
			name: "Minimal container without PRETTY_NAME",
			probe: linuxDistroProbe{
				osRelease: "NAME=\"Alpine Linux\"\nID=alpine\nVERSION_ID=3.20.3\n",
			},
			wantName: "Alpine Linux 3.20.3",
			wantID:   "alpine",
		},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			gotName, gotID := detectLinuxDistroFromProbe(tc.probe)
			if gotName != tc.wantName || gotID != tc.wantID {
				t.Fatalf("got (%q, %q), want (%q, %q)", gotName, gotID, tc.wantName, tc.wantID)
			}
		})
	}
}
