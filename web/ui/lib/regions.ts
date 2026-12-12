import { apiFetch, type DeviceRegion } from "./api";

export interface RegionOption {
  code: string;
  zh: string;
  en: string;
}

/** Curated bilingual names for high-frequency regions and special LAN badge. */
const CURATED_REGIONS: Record<string, { zh: string; en: string }> = {
  LAN: { zh: "内网", en: "LAN" },
  CN: { zh: "中国", en: "China" },
  HK: { zh: "香港", en: "Hong Kong" },
  TW: { zh: "台湾", en: "Taiwan" },
  MO: { zh: "澳门", en: "Macau" },
  JP: { zh: "日本", en: "Japan" },
  SG: { zh: "新加坡", en: "Singapore" },
  US: { zh: "美国", en: "United States" },
  KR: { zh: "韩国", en: "South Korea" },
  DE: { zh: "德国", en: "Germany" },
  GB: { zh: "英国", en: "United Kingdom" },
  FR: { zh: "法国", en: "France" },
  NL: { zh: "荷兰", en: "Netherlands" },
  CA: { zh: "加拿大", en: "Canada" },
  AU: { zh: "澳大利亚", en: "Australia" },
  RU: { zh: "俄罗斯", en: "Russia" },
  IN: { zh: "印度", en: "India" },
  VN: { zh: "越南", en: "Vietnam" },
  TH: { zh: "泰国", en: "Thailand" },
  MY: { zh: "马来西亚", en: "Malaysia" },
  ID: { zh: "印度尼西亚", en: "Indonesia" },
  PH: { zh: "菲律宾", en: "Philippines" },
  CH: { zh: "瑞士", en: "Switzerland" },
  SE: { zh: "瑞典", en: "Sweden" },
  FI: { zh: "芬兰", en: "Finland" },
  NO: { zh: "挪威", en: "Norway" },
  DK: { zh: "丹麦", en: "Denmark" },
  PL: { zh: "波兰", en: "Poland" },
  IT: { zh: "意大利", en: "Italy" },
  ES: { zh: "西班牙", en: "Spain" },
  PT: { zh: "葡萄牙", en: "Portugal" },
  IE: { zh: "爱尔兰", en: "Ireland" },
  AT: { zh: "奥地利", en: "Austria" },
  BE: { zh: "比利时", en: "Belgium" },
  CZ: { zh: "捷克", en: "Czechia" },
  LU: { zh: "卢森堡", en: "Luxembourg" },
  TR: { zh: "土耳其", en: "Turkey" },
  AE: { zh: "阿联酋", en: "United Arab Emirates" },
  IL: { zh: "以色列", en: "Israel" },
  SA: { zh: "沙特阿拉伯", en: "Saudi Arabia" },
  BR: { zh: "巴西", en: "Brazil" },
  MX: { zh: "墨西哥", en: "Mexico" },
  AR: { zh: "阿根廷", en: "Argentina" },
  CL: { zh: "智利", en: "Chile" },
  ZA: { zh: "南非", en: "South Africa" },
  NZ: { zh: "新西兰", en: "New Zealand" },
  UA: { zh: "乌克兰", en: "Ukraine" },
  RO: { zh: "罗马尼亚", en: "Romania" },
  BG: { zh: "保加利亚", en: "Bulgaria" },
  HU: { zh: "匈牙利", en: "Hungary" },
  GR: { zh: "希腊", en: "Greece" },
  IS: { zh: "冰岛", en: "Iceland" },
  KZ: { zh: "哈萨克斯坦", en: "Kazakhstan" },
};

/** Popular quick-select order shown at the top of the Nezha-style region picker. */
export const POPULAR_REGION_CODES = [
  "CN",
  "HK",
  "TW",
  "JP",
  "SG",
  "US",
  "KR",
  "DE",
  "GB",
  "LAN",
] as const;

/** Complete ISO 3166-1 alpha-2 country/region codes supported by flag-icons + LAN. */
const ISO_REGION_CODES = [
  "AD", "AE", "AF", "AG", "AI", "AL", "AM", "AO", "AQ", "AR", "AS", "AT", "AU", "AW", "AX", "AZ",
  "BA", "BB", "BD", "BE", "BF", "BG", "BH", "BI", "BJ", "BL", "BM", "BN", "BO", "BQ", "BR", "BS",
  "BT", "BV", "BW", "BY", "BZ", "CA", "CC", "CD", "CF", "CG", "CH", "CI", "CK", "CL", "CM", "CN",
  "CO", "CR", "CU", "CV", "CW", "CX", "CY", "CZ", "DE", "DJ", "DK", "DM", "DO", "DZ", "EC", "EE",
  "EG", "EH", "ER", "ES", "ET", "FI", "FJ", "FK", "FM", "FO", "FR", "GA", "GB", "GD", "GE", "GF",
  "GG", "GH", "GI", "GL", "GM", "GN", "GP", "GQ", "GR", "GS", "GT", "GU", "GW", "GY", "HK", "HM",
  "HN", "HR", "HT", "HU", "ID", "IE", "IL", "IM", "IN", "IO", "IQ", "IR", "IS", "IT", "JE", "JM",
  "JO", "JP", "KE", "KG", "KH", "KI", "KM", "KN", "KP", "KR", "KW", "KY", "KZ", "LA", "LB", "LC",
  "LI", "LK", "LR", "LS", "LT", "LU", "LV", "LY", "MA", "MC", "MD", "ME", "MF", "MG", "MH", "MK",
  "ML", "MM", "MN", "MO", "MP", "MQ", "MR", "MS", "MT", "MU", "MV", "MW", "MX", "MY", "MZ", "NA",
  "NC", "NE", "NF", "NG", "NI", "NL", "NO", "NP", "NR", "NU", "NZ", "OM", "PA", "PE", "PF", "PG",
  "PH", "PK", "PL", "PM", "PN", "PR", "PS", "PT", "PW", "PY", "QA", "RE", "RO", "RS", "RU", "RW",
  "SA", "SB", "SC", "SD", "SE", "SG", "SH", "SI", "SJ", "SK", "SL", "SM", "SN", "SO", "SR", "SS",
  "ST", "SV", "SX", "SY", "SZ", "TC", "TD", "TF", "TG", "TH", "TJ", "TK", "TL", "TM", "TN", "TO",
  "TR", "TT", "TV", "TW", "TZ", "UA", "UG", "UM", "US", "UY", "UZ", "VA", "VC", "VE", "VG", "VI",
  "VN", "VU", "WF", "WS", "XK", "YE", "YT", "ZA", "ZM", "ZW",
] as const;

let zhDisplayNames: Intl.DisplayNames | null | undefined;
let enDisplayNames: Intl.DisplayNames | null | undefined;

function getIntlRegionName(code: string, lang: "zh" | "en"): string | undefined {
  if (typeof Intl === "undefined" || typeof Intl.DisplayNames !== "function") {
    return undefined;
  }
  try {
    if (lang === "zh") {
      if (zhDisplayNames === undefined) {
        zhDisplayNames = new Intl.DisplayNames(["zh-Hans"], { type: "region" });
      }
      return zhDisplayNames?.of(code);
    }
    if (enDisplayNames === undefined) {
      enDisplayNames = new Intl.DisplayNames(["en"], { type: "region" });
    }
    return enDisplayNames?.of(code);
  } catch {
    return undefined;
  }
}

export function normalizeRegionCode(code?: string | null): string {
  const s = (code || "").trim().toUpperCase();
  if (s === "LAN") return "LAN";
  if (/^[A-Z]{2}$/.test(s)) return s;
  return "";
}

export function getRegionName(code?: string | null, lang: string = "en"): string {
  const norm = normalizeRegionCode(code);
  if (!norm) return "";
  const isZh = lang.toLowerCase().startsWith("zh");
  const curated = CURATED_REGIONS[norm];
  if (curated) return isZh ? curated.zh : curated.en;
  return getIntlRegionName(norm, isZh ? "zh" : "en") || norm;
}

let cachedOptions: RegionOption[] | null = null;

export function getAllRegionOptions(): RegionOption[] {
  if (cachedOptions) return cachedOptions;
  const seen = new Set<string>();
  const orderedCodes: string[] = [];
  for (const code of POPULAR_REGION_CODES) {
    if (!seen.has(code)) {
      seen.add(code);
      orderedCodes.push(code);
    }
  }
  for (const code of ISO_REGION_CODES) {
    if (!seen.has(code)) {
      seen.add(code);
      orderedCodes.push(code);
    }
  }
  cachedOptions = orderedCodes.map((code) => ({
    code,
    zh: getRegionName(code, "zh"),
    en: getRegionName(code, "en"),
  }));
  return cachedOptions;
}

/** Human-friendly concise display text for a device's region. */
export function formatRegionLabel(region?: DeviceRegion | null, lang: string = "en"): string {
  if (!region) return "";
  const isZh = lang.toLowerCase().startsWith("zh");
  const country = getRegionName(region.countryCode, lang);
  const detail = region.label || (isZh ? region.cityZh || region.city : region.city);
  if (country && detail) return `${country} · ${detail}`;
  return detail || country || region.countryCode || "";
}

/** Matches a search query against region code, localized names, city, label, and IP. */
export function matchesRegionQuery(region: DeviceRegion | null | undefined, query: string): boolean {
  if (!region) return false;
  const q = query.trim().toLowerCase();
  if (!q) return true;
  const code = normalizeRegionCode(region.countryCode);
  const candidates = [
    code,
    code ? getRegionName(code, "zh") : "",
    code ? getRegionName(code, "en") : "",
    region.city,
    region.cityZh,
    region.label,
    region.ip,
  ];
  return candidates.some((v) => v && v.toLowerCase().includes(q));
}

export interface UpdateDeviceRegionPayload {
  countryCode?: string;
  label?: string;
  clear?: boolean;
}

interface RegionSaveResult {
  deviceId: string;
  region: DeviceRegion | null;
  error?: "region_directory_sync_failed";
}

export async function updateDeviceRegion(
  deviceId: string,
  payload: UpdateDeviceRegionPayload,
): Promise<RegionSaveResult> {
  const response = await apiFetch("/api/clients/region", {
    method: "PUT",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({
      deviceId,
      countryCode: payload.countryCode ?? "",
      label: payload.label ?? "",
      clear: Boolean(payload.clear),
    }),
  });
  if (response.ok) return response.json();
  if (response.status === 500 && response.headers.get("content-type")?.includes("application/json")) {
    const result = await response.json();
    if (result?.error === "region_directory_sync_failed" && result.deviceId === deviceId) return result;
  }
  throw new Error(`${response.status} ${response.statusText}`);
}
