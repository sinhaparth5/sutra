import {
  Box,
  Clock,
  Code,
  Globe,
  Merge,
  MousePointerClick,
  PenLine,
  Reply,
  Route,
  Split,
  Terminal,
  Webhook,
  type LucideIcon,
} from 'lucide-react'

const icons: Record<string, LucideIcon> = {
  manualTrigger: MousePointerClick,
  scheduleTrigger: Clock,
  webhookTrigger: Webhook,
  if: Split,
  switch: Route,
  merge: Merge,
  setFields: PenLine,
  code: Code,
  httpRequest: Globe,
  executeCommand: Terminal,
  respondToWebhook: Reply,
}
export const nodeIcon = (type: string) => icons[type] ?? Box
