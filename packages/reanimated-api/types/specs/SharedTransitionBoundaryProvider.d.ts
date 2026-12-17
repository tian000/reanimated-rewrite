import type { ViewProps } from 'react-native';
export default function REASharedTransitionBoundary({ children, }: ViewProps & {
    isActive: boolean;
}): import("react").ReactNode;
