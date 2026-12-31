package agentconfig

import (
	"encoding/json"
	"fmt"
	"os"
	"strings"

	"rdev/internal/agent"
)

// ModelConfig is one model offered by a provider.
type ModelConfig struct {
	MaxTokens int                           `json:"maxTokens,omitempty"`
	Thinking  agent.AnthropicThinkingConfig `json:"thinking,omitempty"`
	API       string                        `json:"api,omitempty"`
	ID        string                        `json:"id"`
	Name      string                        `json:"name"`
	Reasoning bool                          `json:"reasoning,omitempty"`
	// ContextWindow is the model's max context tokens, used by the
	// composer context-usage indicator. 0 = unknown (indicator hidden).
	ContextWindow int `json:"contextWindow,omitempty"`
}

// Provider is one configured LLM provider.
type Provider struct {
	API     string        `json:"api,omitempty"`
	ID      string        `json:"id"`
	Name    string        `json:"name"`
	BaseURL string        `json:"base_url"`
	APIKey  string        `json:"api_key"`
	Models  []ModelConfig `json:"models"`
}

// Config is the multi-provider LLM agent configuration, a subset of the
// omp/nicecode model-config.json format. Unknown JSON fields are ignored so
// config files written for the full format keep working here.
type Config struct {
	DefaultModel string     `json:"default_model"`
	Providers    []Provider `json:"providers"`
}

// Load reads and validates a model-config.json file. ${VAR} and
// $VAR in provider api_key values are expanded from the environment.
func Load(path string) (*Config, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	var cfg Config
	if err := json.Unmarshal(data, &cfg); err != nil {
		return nil, fmt.Errorf("parse %s: %w", path, err)
	}
	for i := range cfg.Providers {
		cfg.Providers[i].APIKey = os.ExpandEnv(cfg.Providers[i].APIKey)
	}
	if err := cfg.Validate(); err != nil {
		return nil, fmt.Errorf("parse %s: %w", path, err)
	}
	return &cfg, nil
}

// Validate checks providers, APIs, thinking settings, and uniqueness.
func (c *Config) Validate() error {
	if len(c.Providers) == 0 {
		return fmt.Errorf("no providers configured")
	}
	providerIDs := make(map[string]bool, len(c.Providers))
	modelIDs := make(map[string]bool)
	for _, p := range c.Providers {
		if p.ID == "" {
			return fmt.Errorf("provider with empty id")
		}
		if strings.Contains(p.ID, "/") {
			return fmt.Errorf("provider %q: id must not contain '/'", p.ID)
		}
		if providerIDs[p.ID] {
			return fmt.Errorf("duplicate provider id %q", p.ID)
		}
		providerIDs[p.ID] = true
		if !validAPI(p.API) {
			return fmt.Errorf("provider %q: unsupported api %q", p.ID, p.API)
		}
		if p.BaseURL == "" {
			return fmt.Errorf("provider %q: empty base_url", p.ID)
		}
		if len(p.Models) == 0 {
			return fmt.Errorf("provider %q: no models", p.ID)
		}
		for _, m := range p.Models {
			if !validAPI(m.API) {
				return fmt.Errorf("model %q: unsupported api %q", m.ID, m.API)
			}
			if p.ModelAPI(&m) == "anthropic-messages" {
				if err := m.Thinking.Validate(m.MaxTokens); err != nil {
					return fmt.Errorf("model %q: %w", m.ID, err)
				}
				if m.Reasoning && m.Thinking.Mode == "" {
					return fmt.Errorf("model %q: Anthropic reasoning requires explicit thinking.mode", m.ID)
				}
			}
			if m.ID == "" {
				return fmt.Errorf("provider %q: model with empty id", p.ID)
			}
			canonical := p.ID + "/" + m.ID
			if modelIDs[canonical] {
				return fmt.Errorf("duplicate model id %q", canonical)
			}
			modelIDs[canonical] = true
		}
	}
	return nil
}

// Resolve maps a model reference to its provider and model. A canonical
// "provider/model" reference splits on the first "/"; a bare model id is
// searched across providers in order (first match wins). An empty ref uses
// default_model, falling back to the first provider's first model.
func (c *Config) Resolve(ref string) (provider *Provider, model *ModelConfig, canonical string, err error) {
	if ref == "" {
		ref = c.DefaultModel
	}
	if ref != "" {
		if provider, model, canonical, ok := c.lookup(ref); ok {
			return provider, model, canonical, nil
		}
		return nil, nil, "", fmt.Errorf("unknown model %q", ref)
	}
	if len(c.Providers) == 0 || len(c.Providers[0].Models) == 0 {
		return nil, nil, "", fmt.Errorf("no models configured")
	}
	p := &c.Providers[0]
	m := &p.Models[0]
	return p, m, p.ID + "/" + m.ID, nil
}

func (c *Config) lookup(ref string) (*Provider, *ModelConfig, string, bool) {
	if i := strings.Index(ref, "/"); i >= 0 {
		providerID, modelID := ref[:i], ref[i+1:]
		for pi := range c.Providers {
			p := &c.Providers[pi]
			if p.ID != providerID {
				continue
			}
			for mi := range p.Models {
				if p.Models[mi].ID == modelID {
					return p, &p.Models[mi], ref, true
				}
			}
			return nil, nil, "", false
		}
		return nil, nil, "", false
	}
	for pi := range c.Providers {
		p := &c.Providers[pi]
		for mi := range p.Models {
			if p.Models[mi].ID == ref {
				return p, &p.Models[mi], p.ID + "/" + ref, true
			}
		}
	}
	return nil, nil, "", false
}

// Models returns the catalog advertised to browsers in auth_ok: one entry per
// configured model with its canonical id, display name, provider id, and
// reasoning flag (omitted when false).
func (c *Config) Models() []map[string]any {
	var out []map[string]any
	for _, p := range c.Providers {
		for _, m := range p.Models {
			name := m.Name
			if name == "" {
				name = m.ID
			}
			entry := map[string]any{
				"id":       p.ID + "/" + m.ID,
				"name":     name,
				"provider": p.ID,
			}
			if m.Reasoning {
				entry["reasoning"] = true
			}
			if p.ModelAPI(&m) == "anthropic-messages" && m.Thinking.Mode == "anthropic-adaptive" {
				entry["reasoningLevels"] = []string{"low", "medium", "high"}
			}
			if m.ContextWindow > 0 {
				entry["contextWindow"] = m.ContextWindow
			}
			out = append(out, entry)
		}
	}
	return out
}

// DefaultModelID returns the canonical id of the default model, or "".
func DefaultModelID(c *Config) string {
	if c == nil {
		return ""
	}
	_, _, canonical, err := c.Resolve("")
	if err != nil {
		return ""
	}
	return canonical
}

// ProviderIDs returns the comma-joined provider ids, or "".
func ProviderIDs(c *Config) string {
	if c == nil {
		return ""
	}
	ids := make([]string, 0, len(c.Providers))
	for _, p := range c.Providers {
		ids = append(ids, p.ID)
	}
	return strings.Join(ids, ",")
}

// Enabled reports whether at least one provider has an API key.
func (c *Config) Enabled() bool {
	for _, p := range c.Providers {
		if p.APIKey != "" {
			return true
		}
	}
	return false
}

func validAPI(api string) bool {
	return api == "" || api == "openai-completions" || api == "openai-responses" || api == "anthropic-messages"
}

// ModelAPI returns the effective API dialect for model under provider p.
func (p *Provider) ModelAPI(model *ModelConfig) string {
	if model.API != "" {
		return model.API
	}
	return p.API
}
