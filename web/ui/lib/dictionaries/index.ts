import { en } from "./en";
import { zh } from "./zh";

export const dictionaries = {
  en,
  zh,
} as const;

export type Lang = keyof typeof dictionaries;
export type I18nKey = keyof (typeof dictionaries)["en"];
