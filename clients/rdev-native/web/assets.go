// Package nxweb contains the viewer served by RDev for all NX devices.
package nxweb

import "embed"

//go:embed index.html *.js *.css *.svg *.png *.webmanifest i18n/*.json
var Assets embed.FS
