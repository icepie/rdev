package cuaskill

import (
	"context"
	"encoding/json"
	"strings"
	"testing"
)

func TestSkillListsPackagesAndResourcesAndLoadsCUAGuidance(t *testing.T) {
	tool := &SkillTool{}
	listed, err := tool.Execute(context.Background(), json.RawMessage(`{"action":"list"}`))
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(listed, `"cua-driver"`) {
		t.Fatalf("listed packages = %s", listed)
	}
	files, err := tool.Execute(context.Background(), json.RawMessage(`{"action":"list","skill":"cua-driver"}`))
	if err != nil {
		t.Fatal(err)
	}
	if !strings.Contains(files, `"SKILL.md"`) || !strings.Contains(files, `"WORKFLOW.md"`) || !strings.Contains(files, `"CLI.md"`) {
		t.Fatalf("listed resources = %s", files)
	}
	for file, markers := range map[string][]string{
		"SKILL.md":    {"version: 0.85.1", "CLI.md", "element_token"},
		"WORKFLOW.md": {"Cursor visibility", "CLI.md", "facility_unavailable", "run_steps"},
		"CLI.md":      {"https://cua.ai/driver/install.sh", "https://cua.ai/driver/install.ps1", "cua-driver doctor", "v0.85.1"},
	} {
		request := json.RawMessage(`{"action":"read","skill":"cua-driver","file":"` + file + `"}`)
		got, err := tool.Execute(context.Background(), request)
		if err != nil {
			t.Fatalf("read %s: %v", file, err)
		}
		for _, marker := range markers {
			if !strings.Contains(got, marker) {
				t.Errorf("%s missing %q", file, marker)
			}
		}
	}
}

func TestSkillRejectsUnknownPackagesAndPathTraversal(t *testing.T) {
	tool := &SkillTool{}
	for _, request := range []string{
		`{"action":"read","skill":"missing","file":"SKILL.md"}`,
		`{"action":"read","skill":"cua-driver","file":"../../etc/passwd"}`,
	} {
		if _, err := tool.Execute(context.Background(), json.RawMessage(request)); err == nil {
			t.Errorf("accepted unsafe or unknown request %s", request)
		}
	}
}
